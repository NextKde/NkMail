import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Kos.Ui
import "ProviderProfiles.js" as Profiles

LiquidDialog {
    id: root
    required property var mail
    required property var hostWindow
    objectName: "accountDialog"
    parent: Overlay.overlay
    width: Math.min(580, hostWindow.width - 32)
    height: Math.min(header.implicitHeight + footer.implicitHeight
        + topPadding + bottomPadding + accountFields.implicitHeight, hostWindow.height - 32)
    anchors.centerIn: parent
    title: qsTr("Mail account")
    padding: 20
    topPadding: 4
    bottomPadding: 4
    header: Label {
        text: root.title
        leftPadding: 20; rightPadding: 20; topPadding: 16; bottomPadding: 12
        color: AppTheme.text
        font.pixelSize: 17
        font.weight: Font.DemiBold
    }
    closePolicy: root.submitting ? Popup.NoAutoClose : Popup.CloseOnEscape
    property var original: ({})
    property bool submitting: false
    property int step: 0
    property bool advanced: false
    property string incomingProtocol: "imap"
    function chooseProtocol(protocol) {
        incomingProtocol = protocol
        imapTls.checked = false
        imapPortField.text = protocol === "pop3" ? "995" : "993"
        imapField.text = protocol === "pop3" ? Profiles.popHost(providerChoice.provider) : Profiles.settings(providerChoice.provider).imapHost
    }
    property string savedAccountId: ""
    readonly property var receipt: mail.initialReceipt || ({})
    readonly property bool receiptMatches: receipt.accountId === savedAccountId
    readonly property string receiptState: receiptMatches ? String(receipt.state || "") : ""
    property string setupError: ""
    readonly property var setup: mail.accountSetup || null
    // Bring-your-own-client sign-in. Google's IMAP scope is restricted, so a shared
    // client ID either caps at 100 users or obliges the distributor to pay for an
    // annual security assessment. Letting each user authorise through their own
    // Cloud project keeps both problems out of the shipped application.
    property string credentialMode: "password" // "password" | "google"
    property string googleClientId: ""
    property string googleClientIdCandidate: ""
    property bool googleClientIdRecognised: false
    property string googleHint: ""
    readonly property bool googleUsable: !!root.setup && !root.mail.demo
    property bool googleAwaitingBrowser: root.submitting && root.credentialMode === "google"
        && !!root.setup && root.setup.busy && root.setup.stage === "google"
    // The demo capture cannot start a real flow, so it reports the wait state itself.
    property bool reviewWaitingForBrowser: false
    readonly property bool googleWaiting: root.googleAwaitingBrowser || root.reviewWaitingForBrowser
    function googleConsoleUrl(page) {
        return "https://console.cloud.google.com/" + page
    }
    function beginGoogleSignIn() {
        if (!root.googleUsable || root.submitting || !root.googleClientIdRecognised) return
        root.setupError = ""; root.submitting = true
        root.setup.beginGoogleSignInWithClientId(root.googleClientId, root.googleHint)
    }
    function nextStep() {
        if (!providerChoice.available) return
        incomingProtocol = "imap"
        usernameField.text = addressField.text.trim()
        googleHint = addressField.text.trim()
        const preset = Profiles.settings(providerChoice.provider)
        imapField.text = preset.imapHost; smtpField.text = preset.smtpHost
        imapPortField.text = String(preset.imapPort); smtpPortField.text = String(preset.smtpPort)
        imapTls.checked = preset.imapStartTls
        smtpTls.checked = preset.smtpStartTls
        serverSavesSent.checked = preset.serverSavesSent
        step = 1
    }
    function validateConnection() {
        if (!setup || submitting || !valid()) return
        setupError = ""; submitting = true
        setup.verify(configuration(), passwordField.text)
    }
    function acceptGoogleClientId(text) {
        const candidate = setup ? String(setup.googleClientIdFromPaste(String(text)) || "") : ""
        googleClientIdCandidate = candidate
        googleClientIdRecognised = candidate.length > 0
        if (googleClientIdRecognised) googleClientId = candidate
    }


    function field(map, key, fallback) {
        return map[key] !== undefined ? String(map[key]) : fallback || ""
    }
    function editAccount(account) {
        // No argument keeps the historical behaviour (edit the active account or
        // start a new one). A passed account map pre-fills those fields and keeps
        // its id in `original`, so save() edits that record instead of creating one.
        original = (account && String(account.id || "").length > 0) ? account : (mail.account || ({}))
        incomingProtocol = original.incomingProtocol || "imap"
        nameField.text = field(original, "name")
        addressField.text = field(original, "address")
        usernameField.text = field(original, "username")
        imapField.text = field(original, "imapHost")
        smtpField.text = field(original, "smtpHost")
        imapPortField.text = field(original, "imapPort", "993")
        smtpPortField.text = field(original, "smtpPort", "465")
        imapTls.checked = !!original.imapStartTls
        smtpTls.checked = !!original.smtpStartTls
        caField.text = field(original, "caFile")
        passwordField.text = ""
        providerChoice.currentIndex = original.authMethod === "google_oauth" ? Profiles.ids.indexOf("google") : Profiles.indexForAddress(addressField.text)
        serverSavesSent.checked = !!original.serverSavesSent
        rememberPassword.checked = false
        submitting = false
        setupError = ""; advanced = false
        credentialMode = "password"; googleClientId = ""; googleHint = ""
        googleClientIdCandidate = ""; googleClientIdRecognised = false
        step = 1
        open()
    }
    // Synthetic capture helper, never available to real account sessions.
    function showGooglePasswordReview() {
        if (mail.demo) providerChoice.currentIndex = Profiles.ids.indexOf("google")
    }
    // Synthetic capture helper: shows the browser-wait state without opening a browser.
    function reviewGoogleDevice() {
        if (!mail.demo) return
        reviewWaitingForBrowser = true
    }
    // Synthetic capture helper for the bring-your-own-client panel. The demo client
    // ID is a shape-only sample: it must never authorise anything.
    function reviewGoogleSignIn(sampleAddress) {
        if (!mail.demo) return
        providerChoice.currentIndex = Profiles.ids.indexOf("google")
        addressField.text = sampleAddress
        nextStep()
        credentialMode = "google"
        acceptGoogleClientId("000000000000-demo.apps.googleusercontent.com")
    }
    function addAccount() {
        editAccount({id: "new"})
        original = ({})
        step = 0
    }
    function valid() {
        return addressField.text.trim().length > 0 && usernameField.text.trim().length > 0
            && imapField.text.trim().length > 0 && smtpField.text.trim().length > 0
            && Number(imapPortField.text) > 0 && Number(imapPortField.text) <= 65535
            && Number(smtpPortField.text) > 0 && Number(smtpPortField.text) <= 65535
            && passwordField.text.length > 0
    }
    function configuration() {
        return {
            id: original.id || "", name: nameField.text.trim(), address: addressField.text.trim(),
            incomingProtocol: incomingProtocol, username: usernameField.text.trim(), imapHost: imapField.text.trim(), smtpHost: smtpField.text.trim(),
            imapPort: Number(imapPortField.text), smtpPort: Number(smtpPortField.text),
            imapStartTls: imapTls.checked, smtpStartTls: smtpTls.checked, serverSavesSent: serverSavesSent.checked, caFile: caField.text.trim()
        }
    }
    function save() {
        submitting = true
        const saved = mail.configureAccount(configuration(), passwordField.text, rememberPassword.checked)
        passwordField.text = ""
        // configureAccount returns its persistence result synchronously. A busy
        // mailbox can reject it; unrelated sync must never leave this dialog locked.
        submitting = false
        if (saved) {
            savedAccountId = configuration().id || addressField.text.trim().toLowerCase()
            step = 2
        }
        else setupError = mail.error || qsTr("Account could not be saved. Please retry.")
    }
    onClosed: {
        passwordField.text = ""; submitting = false
    }
    Connections {
        target: root.setup
        function onFinished(success, error) {
            if (!root.submitting) return
            if (success) {
                root.save()
            }
            else { root.submitting = false; root.setupError = error; passwordField.text = "" }
        }
    }
    contentItem: ScrollView {
        id: accountScroll
        contentWidth: availableWidth
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        ScrollBar.vertical.policy: ScrollBar.AsNeeded
        ScrollBar.vertical.interactive: true
        ColumnLayout {
            id: accountFields
            width: accountScroll.availableWidth
            spacing: 12
            Text {
                visible: root.step < 2
                text: root.mail.demo ? qsTr("Example account · synthetic data only. Account changes and sending are disabled in demo mode.")
                    : root.credentialMode === "google" ? qsTr("Sign in with Google so no password is stored. Google then lets this account read and send mail without an app password.")
                    : qsTr("Use the password or app password required by your email provider.")
                color: AppTheme.mutedText; font.pixelSize: 11; Layout.fillWidth: true; wrapMode: Text.Wrap
            }
            SettingsGroup {
                visible: root.step < 2
                title: root.step === 0 ? qsTr("Enter your email address") : qsTr("Email")
                cornerRadius: 8
                SettingsTextField {
                    id: addressField
                    objectName: "accountAddress"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    blockInput: true
                    enabled: !root.submitting
                    readOnly: root.submitting
                    Accessible.name: qsTr("Email")
                    placeholderText: activeFocus ? "" : qsTr("Enter you@example.com")
                    onTextEdited: providerChoice.currentIndex = Profiles.indexForAddress(text)
                }
            }
            SettingsGroup {
                visible: root.step === 1
                title: qsTr("Identity")
                SettingsItem {
                    allowStacking: false; visible: root.step === 1; title: qsTr("Name"); MailSettingsInput { id: nameField; objectName: "accountName"; Layout.fillWidth: true; Layout.preferredWidth: 260; Layout.minimumWidth: 0; enabled: !root.submitting; readOnly: root.mail.demo || root.submitting; Accessible.name: qsTr("Name") } }
                SettingsItem {
                    allowStacking: false; visible: root.step === 1; title: qsTr("Username"); MailSettingsInput { id: usernameField; Layout.fillWidth: true; Layout.preferredWidth: 260; Layout.minimumWidth: 0; enabled: !root.submitting; readOnly: root.mail.demo || root.submitting; Accessible.name: qsTr("Username") } }
                SettingsItem {
                    allowStacking: false;
                    visible: root.step === 1 && root.credentialMode === "password"
                    title: qsTr("Password / app password"); description: qsTr("Stored passwords are never displayed.")
                    MailSettingsInput { id: passwordField; objectName: "accountPassword"; Layout.fillWidth: true; Layout.preferredWidth: 260; Layout.minimumWidth: 0; echoMode: TextInput.Password; enabled: !root.mail.demo && !root.submitting; Accessible.name: qsTr("Password or app password"); placeholderText: qsTr("Enter password or app password") }
                }
                SettingsItem {
                    allowStacking: false;
                    visible: root.step === 1 && root.credentialMode === "password"
                    title: qsTr("Remember password"); description: qsTr("Use the system keychain; no plaintext fallback.")
                    SettingsSwitch { id: rememberPassword; objectName: "rememberPasswordSwitch"; accessibleName: qsTr("Remember password"); onToggled: checked => rememberPassword.checked = checked; enabled: !root.mail.demo && !root.submitting }
                }
                SettingsItem {
                    allowStacking: false;
                    visible: root.step === 1 && providerChoice.provider === "google" && !root.mail.demo
                    title: qsTr("Sign-in method")
                    description: root.credentialMode === "google"
                        ? qsTr("Opens Google in your browser. No password is stored.")
                        : qsTr("An app password is the quickest way to connect a Google account.")
                    LiquidSegmentedControl {
                        objectName: "googleCredentialModeChoice"
                        implicitWidth: 230
                        labels: [qsTr("App password"), qsTr("Google sign-in")]
                        currentIndex: root.credentialMode === "google" ? 1 : 0
                        enabled: !root.submitting
                        onSelectionRequested: function(index) {
                            root.credentialMode = index === 1 ? "google" : "password"
                            root.setupError = ""
                        }
                    }
                }
            }
            SettingsGroup {
                objectName: "googleClientIdGroup"
                visible: root.step === 1 && root.credentialMode === "google"
                title: qsTr("Your Google client ID")
                SettingsItem {
                    allowStacking: false
                    title: qsTr("① Create a Cloud project")
                    description: qsTr("Any name. A personal project is enough; nothing is shared with other NkMail users.")
                    LiquidDialogButton {
                        text: qsTr("Open"); enabled: !root.submitting
                        onClicked: Qt.openUrlExternally(root.googleConsoleUrl("projectcreate"))
                    }
                }
                SettingsItem {
                    allowStacking: false
                    title: qsTr("② Enable the Gmail API")
                    description: qsTr("Needed only to make the client ID usable for mail.")
                    LiquidDialogButton {
                        text: qsTr("Open"); enabled: !root.submitting
                        onClicked: Qt.openUrlExternally(root.googleConsoleUrl("apis/library/gmail.googleapis.com"))
                    }
                }
                SettingsItem {
                    allowStacking: false
                    title: qsTr("③ Create an OAuth client")
                    description: qsTr("Application type must be Desktop app. Web application cannot be used.")
                    LiquidDialogButton {
                        text: qsTr("Open"); enabled: !root.submitting
                        onClicked: Qt.openUrlExternally(root.googleConsoleUrl("auth/clients"))
                    }
                }
                SettingsItem {
                    allowStacking: false
                    title: qsTr("④ Paste the client ID")
                    description: root.googleClientIdRecognised
                        ? qsTr("Recognised. Sign in to check it against your account.")
                        : qsTr("Paste the client ID, the credentials snippet or the downloaded JSON file. A client secret is not needed.")
                    descriptionColor: root.googleClientIdRecognised ? AppTheme.positive : AppTheme.mutedText
                }
                // Stacked on its own row: SettingsItem never mirrors for right-to-left
                // layouts, so a trailing 300 px editor beside Chinese text would begin
                // outside the group. A full-width row avoids that entirely.
                SettingsItem {
                    allowStacking: true
                    title: qsTr("Client ID")
                    MailSettingsInput {
                        id: googleClientIdField
                        objectName: "googleClientId"
                        Layout.fillWidth: true; Layout.preferredWidth: 300; Layout.minimumWidth: 0
                        enabled: !root.submitting && root.googleUsable
                        Accessible.name: qsTr("Google client ID")
                        placeholderText: qsTr("…apps.googleusercontent.com")
                        onTextEdited: root.acceptGoogleClientId(text)
                    }
                }
                SettingsItem {
                    allowStacking: false
                    title: qsTr("Google sign-in")
                    description: root.setup && root.setup.googleConfigurationRejected
                        ? qsTr("Google rejected this client ID. Check the application type is Desktop app and that the ID was copied completely.")
                        : root.googleClientIdRecognised
                            ? qsTr("Authorise Gmail access in your browser.")
                            : qsTr("Paste a client ID above first.")
                    descriptionColor: root.setup && root.setup.googleConfigurationRejected
                        ? AppTheme.destructive : AppTheme.mutedText
                    LiquidDialogButton {
                        objectName: "googleSignInButton"
                        text: qsTr("Sign in with Google")
                        primaryAction: true
                        enabled: !root.submitting && root.googleClientIdRecognised && root.googleUsable
                        onClicked: root.beginGoogleSignIn()
                    }
                }
            }
            RowLayout {
                visible: root.googleWaiting
                Layout.fillWidth: true
                spacing: 10
                MailActivityIndicator {
                    objectName: "googleSignInSpinner"
                    running: root.googleWaiting
                    Layout.preferredWidth: 20; Layout.preferredHeight: 20
                }
                Text {
                    text: qsTr("Waiting for Google in your browser…")
                    color: AppTheme.mutedText; Layout.fillWidth: true; wrapMode: Text.Wrap
                }
            }
            ProviderPicker {
                id: providerChoice
                objectName: "providerChoice"
                visible: root.step === 0
                Layout.fillWidth: true
                enabled: !root.submitting
            }
            Text {
                visible: root.step === 1
                text: providerChoice.guidance
                Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 11; color: AppTheme.mutedText
            }
            Text {
                objectName: "googlePasswordMigrationHint"
                visible: root.step === 1 && root.original.authMethod === "google_oauth"
                text: qsTr("To switch this account to an app password, enter a Google app password below and verify. Cached mail is kept.")
                Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 11; color: AppTheme.mutedText
            }
            SettingsGroup {
                visible: root.step === 1
                title: qsTr("Connection options")
                SettingsItem {
                    title: qsTr("Advanced server settings")
                    SettingsSwitch {
                        objectName: "advancedSettingsSwitch"
                        accessibleName: qsTr("Advanced server settings")
                        checked: root.advanced
                        enabled: !root.submitting
                        onToggled: checked => root.advanced = checked
                    }
                }
                SettingsItem {
                    visible: root.advanced && root.incomingProtocol !== "pop3"
                    title: qsTr("Server automatically saves sent mail")
                    SettingsSwitch {
                        id: serverSavesSent
                        accessibleName: qsTr("Server automatically saves sent mail")
                        enabled: !root.submitting
                        onToggled: checked => serverSavesSent.checked = checked
                    }
                }
            }
            Text {
                visible: root.step === 2
                text: root.receiptState === "loading" ? qsTr("Receiving your first messages…")
                    : root.receiptState === "failed" ? qsTr("Account saved · mail check failed")
                    : root.receiptState === "ready" ? qsTr("Your inbox is ready") : qsTr("Account verified and saved")
                color: AppTheme.text; font.pixelSize: 18
                Layout.fillWidth: true; wrapMode: Text.Wrap
            }
            Text {
                visible: root.step === 2
                text: root.receiptState === "failed" ? String(root.receipt.error || "")
                    : root.receiptState === "loading" ? qsTr("Connecting securely and downloading the newest message headers. You can close this window while mail is fetched.")
                    : qsTr("Open your inbox to read mail. Use Check for mail above the message list, or Ctrl+R, to check again.")
                color: AppTheme.mutedText; font.pixelSize: 12
                Layout.fillWidth: true; wrapMode: Text.Wrap
            }
            MailActivityIndicator {
                objectName: "initialReceiptSpinner"
                visible: root.step === 2 && root.receiptState === "loading"
                running: visible
                Layout.preferredWidth: 20; Layout.preferredHeight: 20
            }
            RowLayout {
                visible: root.submitting
                Layout.fillWidth: true
                spacing: 10
                MailActivityIndicator {
                    objectName: "accountSetupSpinner"
                    running: root.submitting
                    Layout.preferredWidth: 20; Layout.preferredHeight: 20
                }
                Text {
                    text: root.setup && root.setup.stage === "smtp" ? qsTr("Checking outgoing server…") : qsTr("Checking incoming server…")
                    color: AppTheme.mutedText; Layout.fillWidth: true; wrapMode: Text.Wrap
                }
            }
            Text { visible: root.setupError.length > 0; text: root.setupError; color: AppTheme.destructive; Layout.fillWidth: true; wrapMode: Text.Wrap }
            SettingsGroup {
                visible: root.step === 1
                title: root.incomingProtocol === "pop3" ? qsTr("Incoming · POP") : qsTr("Incoming · IMAP")
                SettingsItem {
                    allowStacking: false;
                    title: qsTr("Protocol")
                    description: root.incomingProtocol === "pop3" ? qsTr("POP keeps server copies. Read status, flags and deletion apply only on this device. Sent copies are saved locally; server folders are unavailable.") : ""
                    LiquidSelect {
                        implicitHeight: 24
                        materialForm: true
                        plainTrigger: true
                        indicatorStyle: "upDown"
                        indicatorBackground: true
                        popupMaterialForm: true
                        neutralOptionHighlight: true
                        compactPopup: true
                        popupBorderWidth: 0
                        popupShadowEnabled: true
                        popupFontWeight: Font.Normal
                        appearanceMode: AppTheme.dark ? "dark" : "light"
                        Accessible.name: qsTr("Protocol")
                        objectName: "incomingProtocolChoice"
                        model: providerChoice.provider === "icloud" ? ["IMAP"] : ["IMAP", "POP"]
                        currentIndex: root.incomingProtocol === "pop3" ? 1 : 0
                        enabled: !root.submitting && !root.original.id
                        onActivated: index => root.chooseProtocol(index === 1 ? "pop3" : "imap")
                    }
                }
                SettingsItem {
                    allowStacking: false; title: qsTr("Server"); MailSettingsInput { id: imapField; Layout.fillWidth: true; Layout.preferredWidth: 260; Layout.minimumWidth: 0; enabled: !root.submitting; readOnly: root.mail.demo || root.submitting; Accessible.name: qsTr("Incoming server"); placeholderText: root.incomingProtocol === "pop3" ? "pop.example.invalid" : "imap.example.invalid" } }
                SettingsItem {
                    allowStacking: false; visible: root.advanced; title: qsTr("Port"); MailSettingsInput { id: imapPortField; Layout.preferredWidth: 90; Layout.minimumWidth: 0; enabled: !root.submitting; readOnly: root.mail.demo || root.submitting; Accessible.name: qsTr("Incoming port"); validator: IntValidator { bottom: 1; top: 65535 } } }
                SettingsItem {
                    allowStacking: false;
                    visible: root.advanced; title: qsTr("STARTTLS"); description: qsTr("Off uses implicit TLS, not plaintext.")
                    SettingsSwitch { id: imapTls; accessibleName: qsTr("Incoming STARTTLS"); enabled: !root.mail.demo && !root.submitting; onToggled: checked => { imapTls.checked = checked; imapPortField.text = root.incomingProtocol === "pop3" ? (checked ? "110" : "995") : (checked ? "143" : "993") } }
                }
            }
            SettingsGroup {
                visible: root.step === 1
                title: qsTr("Outgoing · SMTP")
                SettingsItem {
                    allowStacking: false; title: qsTr("Server"); MailSettingsInput { id: smtpField; Layout.fillWidth: true; Layout.preferredWidth: 260; Layout.minimumWidth: 0; enabled: !root.submitting; readOnly: root.mail.demo || root.submitting; Accessible.name: qsTr("SMTP server"); placeholderText: "smtp.example.invalid" } }
                SettingsItem {
                    allowStacking: false; visible: root.advanced; title: qsTr("Port"); MailSettingsInput { id: smtpPortField; Layout.preferredWidth: 90; Layout.minimumWidth: 0; enabled: !root.submitting; readOnly: root.mail.demo || root.submitting; Accessible.name: qsTr("SMTP port"); validator: IntValidator { bottom: 1; top: 65535 } } }
                SettingsItem {
                    allowStacking: false;
                    visible: root.advanced; title: qsTr("STARTTLS"); description: qsTr("Off uses implicit TLS, not plaintext.")
                    SettingsSwitch { id: smtpTls; accessibleName: qsTr("Outgoing STARTTLS"); enabled: !root.mail.demo && !root.submitting; onToggled: checked => { smtpTls.checked = checked; smtpPortField.text = checked ? "587" : "465" } }
                }
            }
            SettingsGroup {
                visible: root.step === 1 && root.advanced
                title: qsTr("Trust")
                SettingsItem {
                    allowStacking: false;
                    title: qsTr("CA file"); description: qsTr("Optional PEM path; blank uses system trust.")
                    MailSettingsInput { id: caField; Layout.fillWidth: true; Layout.preferredWidth: 260; Layout.minimumWidth: 0; enabled: !root.submitting; readOnly: root.mail.demo || root.submitting; Accessible.name: qsTr("CA file"); placeholderText: qsTr("System certificates") }
                }
            }
            Text { visible: root.step < 2 && !!root.mail.error; text: root.mail.error; color: AppTheme.destructive; font.pixelSize: 11; Layout.fillWidth: true; wrapMode: Text.Wrap }
        }
    }
    footer: Item {
        implicitHeight: 54
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 20; anchors.rightMargin: 20; anchors.topMargin: 8; anchors.bottomMargin: 16
            spacing: 8
            LiquidDialogButton { text: qsTr("Disconnect"); destructive: true; visible: root.step === 1 && root.original.id === root.mail.currentAccountId && root.mail.configured && !root.mail.demo; enabled: !root.submitting && !root.mail.sending; onClicked: { root.mail.disconnectAccount(); root.close() } }
            Item { Layout.fillWidth: true }
            LiquidDialogButton {
                objectName: "retryInitialReceiptButton"
                visible: root.step === 2 && root.receiptState === "failed"
                text: qsTr("Retry mail check")
                primaryAction: true
                enabled: !root.mail.busy && !root.mail.sending
                onClicked: root.mail.retryInitialReceipt(root.savedAccountId)
            }
            LiquidDialogButton {
                objectName: "openAccountInboxButton"
                visible: root.step === 2
                text: qsTr("Open inbox")
                primaryAction: root.receiptState !== "failed"
                enabled: !root.mail.busy && !root.mail.sending
                onClicked: { root.mail.openAccountInbox(root.savedAccountId); root.close() }
            }
            LiquidDialogButton { text: root.mail.demo || root.step === 2 ? qsTr("Done") : qsTr("Cancel"); enabled: !root.submitting; onClicked: root.close() }
            LiquidDialogButton {
                text: qsTr("Back")
                visible: root.step === 1 && !root.original.id
                enabled: !root.submitting
                onClicked: root.step = 0
            }
            LiquidDialogButton {
                objectName: "continueAccountButton"
                text: qsTr("Continue")
                visible: root.step === 0
                enabled: !root.submitting && !root.mail.busy && !root.mail.sending && providerChoice.available && /^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(addressField.text.trim())
                onClicked: root.nextStep()
            }
            LiquidDialogButton {
                objectName: "connectAccountButton"
                visible: !root.mail.demo && root.step === 1 && root.credentialMode === "password"
                text: root.submitting ? qsTr("Checking…") : qsTr("Verify and save")
                primaryAction: true
                enabled: !root.submitting && !root.mail.busy && !root.mail.sending && root.valid()
                onClicked: root.validateConnection()
            }
            LiquidDialogButton {
                objectName: "connectGoogleAccountButton"
                visible: !root.mail.demo && root.step === 1 && root.credentialMode === "google"
                text: root.submitting ? qsTr("Checking…") : qsTr("Sign in with Google")
                primaryAction: true
                enabled: !root.submitting && !root.mail.busy && !root.mail.sending && root.googleClientIdRecognised
                    && addressField.text.trim().length > 0
                onClicked: root.beginGoogleSignIn()
            }
            LiquidDialogButton {
                objectName: "cancelGoogleSignInButton"
                visible: root.googleWaiting
                text: qsTr("Cancel sign-in")
                enabled: !root.mail.sending
                onClicked: { root.setup.cancelGoogleSignIn(); root.submitting = false }
            }
        }
    }
}
