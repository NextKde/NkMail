# NkMail · Google OAuth 生产化上线清单（个人开发者）

> 目标：把现有 OAuth 后端从「测试状态 / 应用密码」升级为 **In production + 已通过验证**，
> 让任何 Gmail 用户点「使用 Google 账号登录」就能接入，且 refresh token 不再 7 天过期。
>
> 前提事实：代码链路已完整（`src/auth/GoogleOAuth.cpp`，PKCE + 本地回调 + ID token 校验 +
> refresh 单飞与轮换 + XOAUTH2 in `src/mail/backend.cpp:143-157`）。本清单只覆盖**上线前必须改的部分**。
>
> 撰写：2026-12-02

---

## 0. 先看清一件事：验证能不能过，决定权不在代码

| 关卡 | 谁审 | 个人开发者可行性 |
|---|---|---|
| 品牌验证（首页/隐私政策/域名/Logo） | Google 自动 + 人工 | 可行，**零成本**（域名费除外） |
| 受限范围审核（`https://mail.google.com/`） | Trust & Safety 人工 | 可行，**没有「必须是公司」的条款**；被拒基本是材料不合格 |
| CASA 安全评估 | 第三方授权实验室（ADA authorized lab） | 可行，**最低约 $499–$855/年**，需每年重做 |

**结论**：个人开发者可以走到生产状态，成本主要是每年一次 CASA 评估费 + 域名，不是资质。

### 0.1 费用明细（2026-12 实查各家公开报价）

Google 本身**不收费**。收费的是第三方评估实验室，而且**价差极大**，不要只看 Google 邮件里推荐的那家。

| 提供方 | CASA AL1（桌面/移动） | 说明 |
|---|---|---|
| Secusy（ValueMentor 执行） | **$599** Basic / $799 Advanced / $999 Express | 桌面与移动单独计价；含 LoV 并代提交给 Google |
| VM Cyber（ValueMentor） | **$599** Basic / $1,500 / $3,000 | Basic 含 1 次扫描 + 5 次复扫，LoV 约 12 天 |
| TAC Security | $675 / $855 / $3,600 | 老牌，报价最高 |
| AL2（若被指派） | $2,999–$5,400 | 手工渗透测试，小规模应用一般不会落到这档 |

- **年限**：LoV 有效期 **1 年**，到期必须重做（Google 会邮件通知）
- **可以自选实验室**：Google 邮件里点名的那家只是**推荐**，用任何 ADA 授权实验室都行
- **一次性**：按每个应用 / 每个 OAuth Client ID 计费，不是按用户数
- 外加快**域名费**（几十元/年）；首页和隐私政策可托管在 GitHub Pages，**托管费 0**
- **企业邮箱/域名不是付费项**，但隐私政策里必须有一个可联系的支持邮箱

也就是说：**最低每年约 $499–$599 + 域名费**，比外界常说的"几千美元"低一个量级。

### 0.2 哪些情况**完全不用花钱**（官方列出的验证豁免）

如果只想先跑通、暂时不公开分发，这几种路径一分钱不用交，但要接受对应限制：

| 路径 | 花钱 | 限制 |
|---|---|---|
| **Personal mode**（项目建成就设为个人模式） | 0 | 只有创建者自己的 Google 账号能用；**不可逆**，之后无法转成对外应用 |
| 个人模式之外的 **<100 用户** | 0 | 用户看到"未验证应用"警告；**项目终身** 100 个新用户上限，不可重置 |
| **Workspace 内部使用**（Internal） | 0 | 仅本组织账号可用，需管理员批准 |
| 企业管理员把你的 Client ID 加进 **Trusted apps** | 0 | 只对该 Workspace 组织生效 |

注意：**只要申请了 `https://mail.google.com/`，Testing 之外的公开分发就一定走验证 + CASA。**
Google 原文里那条"从服务器/通过服务器访问数据才需评估"的口径，实务上**不构成豁免**
（Mimestream、K-9 这类纯本地客户端同样被要求做了评估）。但反过来说 ——
**如果 Google 最终判定你的应用"没有服务器访问路径"，这一项评估费可以降到 $0**，
所以提交时在审核表里如实写明"无后端、令牌只存本机密钥环"是有实际回报的（能省则省，但不要按此做预算）。

### 0.3 开源项目大多怎么处理的（2026-12 实查）

公开邮件客户端的做法基本只有三种，成本差别很大：

| 做法 | 代表项目 | 维护者成本 | 用户体验 |
|---|---|---|---|
| **自建 Client ID 并发正式版** | Thunderbird 桌面、Mailspring、Mimestream（闭源） | CASA $540–$855/年 + 品牌材料 | 最好，开箱登录 |
| **BYO Client ID**（用户自己在 Cloud Console 建一个，粘贴进应用） | rclone、DAVx⁵、mmm、tersa、Curier、Godwit | **$0** | 中等，首次要 5–10 分钟建项目 |
| **只提供应用专用密码** | 秀丸メール（2025-04 起放弃 OAuth） | **$0** | 差，需开两步验证、生成 16 位密码 |

- **BYO Client ID 的关键点**：每个用户用自己的 Cloud 项目 ⇒ 相当于"只有自己用"，
  100 用户上限与 CASA 都不触发；需要发的只是一个 Client ID（无 secret，PKCE 公共客户端）。
- **秀丸メール的先例**：日本开发商 Saito Kobo 因 CASA 年审"最少约 10 万日元 + 全英文沟通"，
  2025-04 主动放弃自带 OAuth，退回应用专用密码。这是"小团队扛不住年审"的典型样本。
- ⚠️ **不要走"借用 Thunderbird 的 Client ID"这条路**。网上流传的 Mozilla/Mailspring
  Client ID+Secret 确实能用，但违反 Google APIs ToS §5b（凭据不得内置于开源项目、
  不得供他人复用），随时可能被封，且等于把用户的邮件权限挂在别人项目上。

**对 NkMail 的建议**：BYO Client ID 作为默认路径（$0，先能让任何人用起来），
自有 Client ID + 正式验证作为可选进阶（面向不想建 GCP 项目的用户）。两者复用同一套
OAuth 代码，只是 `client_id` 来源不同 —— 详见 `src/auth/GoogleOAuth.cpp:218`（当前 `valid()`
硬校验 `.apps.googleusercontent.com` 后缀，BYO 模式下这个校验正好还成立）。

---

## 1. 注册与配置（一次性，约 1 天）

### 1.1 Google Cloud 项目
- [ ] 新建项目，命名与最终品牌一致（同意屏上显示的就是它）
- [ ] 在 **Google Auth Platform → Branding** 配置：
  - 应用名称（与首页标题一致）
  - 应用 Logo（120×120 PNG，≤1MB）
  - 支持邮箱（必须是你能收信的，Google 只在这发审核邮件）
  - 开发者联系邮箱
  - 授权域名（下一步验证的那个域名）
- [ ] **Audience → User type = External**

### 1.2 OAuth 客户端（关键：类型决定能否用 PKCE 无密钥）
- [ ] 创建客户端，类型 **桌面应用（Desktop app）**
- [ ] 不要选 Web 类型——Web 类型在换 token 时强制 `client_secret`，而桌面客户端无法保密
- [ ] 下载的 `client_secret_*.json` **不要进仓库**，放到仓库外路径（如 `~/secrets/`）
- [ ] 构建时注入：
  ```sh
  cmake -S . -B build/release \
    -DNKMAIL_GOOGLE_OAUTH_CLIENT_FILE=$HOME/secrets/google-oauth-client.json \
    -DNKMAIL_REQUIRE_GOOGLE_OAUTH=ON
  ```
  （`CMakeLists.txt:36-53` 已实现，会打进 `:/oauth/google-client.json`）

### 1.3 范围（已最小化，不要加）
```
openid
https://www.googleapis.com/auth/userinfo.email
https://mail.google.com/
```
- 第三项是 IMAP/SMTP XOAUTH2 的**唯一**可用范围，属 restricted
- **不要**申请 `gmail.modify` / `gmail.readonly` / `gmail.send` 等 Gmail API 范围——
  它们对 IMAP 无效，只会扩大审核面积
- `https://mail.google.com/` 覆盖全部读写删，理由说明写「完整 IMAP/SMTP 邮件客户端」

---

## 2. 域名与页面（审核最常被打回的地方）

### 2.1 域名硬要求
- [ ] **必须是自有独立域名**。`*.github.io`、`*.pages.dev`、`*.web.app` 这类共享域名**过不了**
- [ ] 在 Cloudflare / 注册商买一个，几十块/年
- [ ] GitHub Pages 绑定自定义域名（CNAME 文件即可），托管费 0
- [ ] 在 **Google Search Console** 验证所有权（DNS TXT 记录）
- [ ] 该 TXT 记录**永久保留**——删了验证状态会掉

### 2.2 首页（Homepage）
必须"像一个真实产品页"，不是登录页，也不是"Coming soon"。
- [ ] 应用名 + 一句话说明（"面向 KDE Plasma 的原生邮件客户端"）
- [ ] 功能截图（用合成数据）
- [ ] 下载 / 安装方式
- [ ] 首页底部链接到隐私政策（**与同意屏里填的 URL 完全一致**）

### 2.3 隐私政策（被打回的头号原因）
必须公开可访问、无需登录、与首页**同域名**，且**显式**覆盖以下四项。
写"我没有服务器所以不适用"会直接被拒——**没有服务器也要写"不在服务器上存储"**。

- [ ] **收集了什么**：Google 账号邮箱、OAuth 访问令牌与刷新令牌
- [ ] **怎么用**：仅用于通过 IMAP/SMTP 收发用户自己的邮件，在用户设备上本地处理
- [ ] **存在哪**：令牌存于系统密钥环（KWallet/GNOME Keyring），**不上传任何服务器**；本应用无后端
- [ ] **是否共享/传输给第三方**：明确写"不共享、不转让、不出售给任何第三方"
- [ ] **保护措施**：全程 TLS、PKCE、令牌仅存本机密钥环、无明文密码
- [ ] **保留与删除**：用户删除账号即清除密钥环条目与本地数据库；提供删除步骤
- [ ] **Google 有限使用声明（Limited Use）**：原文照抄 Google 要求的那一段，
      `"NkMail's use and transfer to any other app of information received from Google APIs will adhere to the Google API Services User Data Policy, including the Limited Use requirements."`
- [ ] **每类数据的用途表**：按范围逐条列出用途（审核会核对你用到的功能是否落在这个说明里）

---

## 3. 演示视频（唯一能证明你用到了该范围的东西）

- [ ] 上传 YouTube，**不公开（unlisted）**，**英文界面/英文旁白**
- [ ] 时长 2–4 分钟，必须一镜到底不剪辑混淆
- [ ] 内容顺序：
  1. 从首页点击「使用 Google 账号登录」（**按钮须符合 Google 品牌规范**）
  2. **浏览器地址栏清晰可见 client_id**（审核明确要看这个）
  3. 同意屏完整走过，左侧语言**切到 English**，可见勾选的正是 `mail.google.com` 范围
  4. 回到 NkMail：收件箱同步出真实邮件（可用测试 Gmail 账号）
  5. 发送一封邮件、标记已读/删除——证明"完整读写"确实用到了
- [ ] 如果有多套客户端（桌面 + 移动），每套都要演示

---

## 4. 提交与时间线（实测区间）

1. [ ] Audience → **Published status = In production**（这一步后用户会看到"未验证应用"警告，可先小范围内测）
2. [ ] 点击 **Prepare for verification / Submit for verification**
3. [ ] 填写范围理由（见 2.3 的用途表，语言英文）
4. [ ] 品牌审核：**2–3 个工作日**
5. [ ] 受限范围审核：**2–6 周**，通常有 1–2 轮往返
6. [ ] 通过后 Google Trust & Safety 邮件通知进行 CASA
7. [ ] CASA Tier 2：**1–3 周**（含整改），拿到 LOA（Letter of Validation）
8. [ ] 12 个月后**重新验证 + 重新评估**

**合计：正常 4–8 周日历时间，自己投入 2–4 个工作日，每年 $540–$1,800。**

> 未通过验证前：生产者状态可以先用，但有 **项目终身 100 个新用户上限**（不可重置），
> 且每个用户会看到"未验证应用 → 高级 → 继续（不安全）"。这个上限是**项目级的**，
> 不是每年刷新——所以不要拿生产项目随便给别人试用。

---

## 5. 代码侧必须改的地方（上线前检查）

### 5.1 token 校验要兼容「无 scope 字段」的响应
`GoogleOAuth.cpp:115-116` 当前逻辑：
```cpp
if (tokens.contains("scope") && !tokens.value("scope").toString().split(' ').contains("https://mail.google.com/"))
    throw GoogleOAuthError(MissingPermission);
```
- 刷新响应当前**不强制**带 `scope`（Google 只在范围收窄时返回），这个写法本身没错
- 但要确认：如果 Google 返回的 `scope` 用逗号或换行分隔，`split(' ')` 会误判 → 改成按空白切分
- [ ] 用真实账号跑一次刷新，抓一次响应确认

### 5.2 账号迁移：应用密码 → OAuth
已有账号用 `authMethod = "password"` 存了应用密码，不能强制重登。
- [ ] 在账号设置里加「改用 Google 账号登录」，复用 `AccountSetup::beginGoogleSignIn`
- [ ] 成功后：`authMethod` 改 `google_oauth`，keychain 里的密码条目删除，**本地邮件库保留**（按邮箱匹配 id）
- [ ] `AccountSession.cpp:40` 的密钥作用域带了 `:google-oauth` 后缀，切换时会导致 scope 变化，
      迁移逻辑要显式处理，否则会触发全量重同步

### 5.3 撤销/失效的提示文案
当前 `backend.cpp:145,155` 在 token 失效时提示「请输入应用密码重新连接」。
如果公开版保留了两条路，这个文案是通的；如果只留 OAuth，要改成「重新登录」。
- [ ] 按最终产品形态决定

### 5.4 应用密码路径是否保留
- Workspace 账号（企业域名）**2025-03-14 起已禁止 IMAP/SMTP 基础认证**，
  应用密码对它们无效 → 这类用户**只能走 OAuth**
- 个人 `@gmail.com` 仍可用应用密码（需两步验证），但 Google 明确不推荐
- 建议：**保留应用密码作为降级路径**，但对 Workspace 域名直接引导到 OAuth
- [ ] 在 `ProviderProfiles.js` 里按域名/ MX 区分提示

### 5.5 客户端 ID 的保密
- Google API 服务条款 §5b 写明**开发者凭据不得内嵌在开源项目里**
- 本项目仓库是 public（`AGENTS.md:12`），所以：
  - [ ] client JSON **绝不能进 git**（目前靠构建参数注入，正确）
  - [ ] CI 用 `secrets.GOOGLE_OAUTH_CLIENT_JSON` 注入，**不要**提交
  - [ ] 二进制里的 client_id 必然可被提取——这是桌面应用的既成事实，Google 接受；
        条款约束的是**仓库**
  - [ ] README 注明：fork 者必须自建 OAuth 客户端，不得复用本项目 ID

### 5.6 密钥环与令牌
- [ ] 确认 `CredentialStore` 在所有发行版上都可用（KWallet 缺失时要给明确错误，不静默降级）
- [ ] 令牌只有 refresh token 进 keychain，access token 只在内存——现状已是如此
- [ ] 轮换：`GoogleTokens::observeRotation` 已接 `AccountSession`，确认写回 keychain 成功

---

## 6. CASA 评估实操

- [ ] 收到 Google 邮件后，从 **App Defense Alliance 授权实验室名单**里**自己挑**（邮件里推荐的那家可以不选）
- [ ] 优先询价这几家：**Secusy / VM Cyber（ValueMentor 执行）** 桌面 AL1 约 **$599**；TAC Security $675–$855 起
- [ ] 级别由 Google 指派（AL1 / AL2），**不能自选**；小规模邮件客户端通常 AL1
- [ ] 需要准备的：架构/数据流说明（含是否有第三方数据处理方）、自评问卷（SAQ）、
      屏幕录像或测试账号（实验室跑认证扫描用）、Google 的评估通知邮件
- [ ] 评估项基于 **OWASP ASVS**（CASA 规范 v2.1.x，六大类：认证/会话/访问控制/传输/输入校验/配置）
- [ ] 本项目天然的加分项（都已具备）：PKCE + state 校验、TLS 全程验证、令牌只在系统密钥环、
      access token 只在内存、无服务端、无日志泄漏令牌（`GoogleOAuth.cpp:98-102` 只记枚举错误码）
- [ ] **可能被挑刺的点**：无后端但有本地 SQLite 存邮件正文 → 需说明本地库的加密/权限策略；
      建议提前在文档里写清（KDE 下为 `~/.local/share/` 下的用户私有目录，仅属主可读）
- [ ] 上线后每年重做一次，**把成本算进定价或维持预算**
- [ ] `docs/GOOGLE_OAUTH.md` 的记录方式保持——把 LoV 日期与评估方写进去

---

## 7. 提交前最后一遍自检

| 检查项 | 为什么 |
|---|---|
| 首页不是 GitHub Pages 子域 | 共享域名必拒 |
| 隐私政策与首页同域且互相链接 | 跨域或死链必拒 |
| 隐私政策有 Limited Use 段落 | 缺这一段几乎必拒 |
| 视频里能看到地址栏 client_id | 审核硬性要求 |
| 视频里同意屏语言为 English | 审核硬性要求 |
| 只申请 3 个范围 | 多申请 = 拒绝 |
| 生产项目没有随便发给别人试用 | 100 用户终身上限 |
| client JSON 不在 git 历史里 | ToS + 一旦泄露要轮换全部令牌 |

---

## 附：与 Microsoft 的对比（供决策参考）

| | Google | Microsoft |
|---|---|---|
| 注册 | GCP 项目 + OAuth 客户端 | Entra 应用注册（个人 MSA 需先建 Azure 免费账户拿租户） |
| 审批 | 验证 + CASA，4–8 周 | **不需要**（个人账号开箱可用） |
| 年度成本 | **$499–$855（CASA AL1）+ 域名** | 0 |
| 想显示"已验证发布者"徽章 | 即上面的验证流程 | 需 **Microsoft AI Cloud Partner Program** 账号（要营业执照等企业登记信息，个人拿不到），所以个人开发者**没有蓝标**但功能不受影响 |
| 个人账号 | 需两步验证才能用应用密码；OAuth 无此限制 | 需在 Outlook 网页版手动开 IMAP |
| 工作账号 | Workspace 管理员可能限制第三方应用 | 2025-11 起默认需租户管理员同意 |

结论不变：Microsoft 属于「技术活」，Google 属于「合规活」。做 Google 这一步要按
「一个上架产品」而不是「一个自用工具」来准备材料。
