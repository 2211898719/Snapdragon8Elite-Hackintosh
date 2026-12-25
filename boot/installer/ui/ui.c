/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Screens of the Xiaomi Pad 8 Pro (piano) touch installer.
 * Adapted from yzddmr6/onepluspad-2pro-macos boot/installer/ui/ui.c (BSD-2-Clause-Patent).
 * Geometry is tuned for the 3200x2136 panel (239x163 mm, ~13.4 px/mm): touch targets are >= 116 px.
 * Adds an explicit auto-login toggle on the macOS administrator screen and offline bundle support.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ui.h"

#define W 3200
#define H 2136
#define M 160

#define C_BG 0x0A0B0E
#define C_IDLE 0x14161B
#define C_SEL 0x20242D
#define C_BDR 0x262A33
#define C_BDR_SEL 0xE8ECF4
#define C_WELL 0x1B1E26
#define C_FG 0xF2F4F8
#define C_MUTED 0x8E94A0
#define C_AMBER 0xF5B971
#define C_PRESSED 0xC9CED8

#define REPO_URL "github.com/mccding/Snapdragon8Elite-Hackintosh"
#define LINUX_URL "github.com/yzddmr6/xiaomipad-8pro-mainline"

/* ---- text ---- */

enum {
    S_HEADER, S_FOOTER, S_HERO, S_PROJECT_VERSION, S_START, S_OTHER_LANG, S_THIS_TABLET, S_MODEL,
    S_PRODUCT, S_MEMORY, S_SYSTEMS, S_NONE, S_BATTERY, S_CHARGING, S_BOOTLOADER, S_UNLOCKED, S_LOCKED,
    S_MAINTAIN, S_INSTALLED, S_THIS_RELEASE, S_LAYOUT_TITLE, S_REGION, S_CONTINUE, S_BACK, S_WIFI_TITLE,
    S_ACCOUNT, S_USER, S_REPEAT, S_DEFAULT, S_DEFAULT_HINT, S_PUBLIC, S_AUTOLOGIN_ON, S_AUTOLOGIN_OFF,
    S_RESERVED, S_BAD_USER, S_BAD_PASSWORD,
    S_WIFI_NEED, S_SCAN, S_NO_NETWORKS, S_OPEN, S_NETWORK, S_PICK_NETWORK, S_PASSWORD, S_SHOW, S_HIDE,
    S_PROXY, S_PROXY_HINT, S_CONNECT, S_CONNECTING, S_ERR_AUTH, S_ERR_DHCP, S_ERR_DNS, S_ERR_PROXY, S_ERR_TIMEOUT,
    S_CONFIRM_TITLE, S_CONFIRM_RESTORE, S_ERASE, S_KEEP,
    S_SIZES, S_LINUX_LATER, S_MINUTES, S_HOLD, S_STARTING, S_INSTALLING, S_UPDATING, S_RESTORING, S_ETA_MIN,
    S_ETA_LESS, S_CHARGER, S_DONE, S_RESTORED, S_REBOOT, S_REBOOT_ANDROID, S_REBOOT_IN, S_UNMARKED,
    S_ERR_TITLE, S_ERR_STEP, S_ERR_HELP_LOG, S_ERR_HELP, S_RETRY, S_POWEROFF, S_COUNT
};

static const char *const STR[S_COUNT][2] = {
    [S_HEADER] = { "小米平板 8 Pro · macOS 安装", "Xiaomi Pad 8 Pro · macOS Installer" },
    [S_FOOTER] = { "Snapdragon8Elite-Hackintosh · " REPO_URL, "Snapdragon8Elite-Hackintosh · " REPO_URL },
    [S_HERO] = { "在这台平板上安装 macOS", "Install macOS on this tablet" },
    [S_PROJECT_VERSION] = { "项目版本 %s", "Project version %s" },
    [S_START] = { "开始", "Start" },
    [S_OTHER_LANG] = { "English", "中文" },
    [S_THIS_TABLET] = { "这台平板", "This tablet" },
    [S_MODEL] = { "型号", "Model" },
    [S_PRODUCT] = { "小米平板 8 Pro", "Xiaomi Pad 8 Pro" },
    [S_MEMORY] = { "内存与存储", "Memory and storage" },
    [S_SYSTEMS] = { "现有系统", "Installed systems" },
    [S_NONE] = { "无", "None" },
    [S_BATTERY] = { "电量", "Battery" },
    [S_CHARGING] = { "正在充电", "charging" },
    [S_BOOTLOADER] = { "Bootloader", "Bootloader" },
    [S_UNLOCKED] = { "已解锁", "Unlocked" },
    [S_LOCKED] = { "未解锁", "Locked" },
    [S_MAINTAIN] = { "安装与更新", "Install and update" },
    [S_INSTALLED] = { "已安装 %s · %s", "Installed %s · %s" },
    [S_THIS_RELEASE] = { "本版 %s · macOS %s", "This release %s · macOS %s" },
    [S_LAYOUT_TITLE] = { "选择布局", "Choose a layout" },
    [S_REGION] = { "语言与地区", "Language and region" },
    [S_CONTINUE] = { "继续", "Continue" },
    [S_BACK] = { "返回", "Back" },
    [S_WIFI_TITLE] = { "连接 Wi‑Fi", "Connect to Wi‑Fi" },
    [S_WIFI_NEED] = { "安装需要下载约 %.1f GiB，请连接可以上网的网络。",
                      "The installer downloads about %.1f GiB. Join a network with internet access." },
    [S_SCAN] = { "刷新", "Refresh" },
    [S_NO_NETWORKS] = { "没有找到网络", "No networks found" },
    [S_OPEN] = { "开放", "Open" },
    [S_NETWORK] = { "网络", "Network" },
    [S_PICK_NETWORK] = { "在左边选择网络", "Choose a network on the left" },
    [S_ACCOUNT] = { "macOS 管理员", "macOS administrator" },
    [S_USER] = { "用户名", "Username" },
    [S_REPEAT] = { "确认密码", "Confirm password" },
    [S_DEFAULT] = { "使用默认账户", "Use default account" },
    [S_DEFAULT_HINT] = { "默认账户名：piano", "Default user: piano" },
    [S_PUBLIC] = { "默认密码公开，建议在右侧设置你自己的管理员账户和密码。",
                   "The default account is public. Set your own administrator username and password on the right." },
    [S_AUTOLOGIN_ON] = { "开机自动登录：已开启", "Auto-login on boot: On" },
    [S_AUTOLOGIN_OFF] = { "开机自动登录：已关闭", "Auto-login on boot: Off" },
    [S_RESERVED] = { "系统账户名已占用，请换一个。", "Choose a name other than a system account." },
    [S_BAD_USER] = { "以小写字母开头，限小写字母、数字和下划线，最多 31 位。",
                     "Start with a lowercase letter. Use up to 31 lowercase letters, digits or underscores." },
    [S_BAD_PASSWORD] = { "密码不能为空，两次输入须一致。", "Enter the same nonempty password twice." },
    [S_PASSWORD] = { "密码", "Password" },
    [S_SHOW] = { "显示", "Show" },
    [S_HIDE] = { "隐藏", "Hide" },
    [S_PROXY] = { "HTTP 代理（可选）", "HTTP proxy (optional)" },
    [S_PROXY_HINT] = { "主机:端口", "host:port" },
    [S_CONNECT] = { "连接", "Connect" },
    [S_CONNECTING] = { "正在连接 %s…", "Connecting to %s…" },
    [S_ERR_AUTH] = { "密码不对，请重新输入。", "The password is not correct." },
    [S_ERR_DHCP] = { "已连上，但没有拿到网络地址。", "Joined, but no network address was assigned." },
    [S_ERR_DNS] = { "已连上，但这个网络没有提供 DNS。请换一个网络，或填写 IP 地址形式的 HTTP 代理。",
                    "Joined, but this network provides no DNS. Choose another network, or enter an HTTP proxy by IP." },
    [S_ERR_PROXY] = { "连不上这个 HTTP 代理，请检查地址和端口。", "Cannot reach this HTTP proxy. Check its address and port." },
    [S_ERR_TIMEOUT] = { "连接超时。", "The connection timed out." },
    [S_CONFIRM_TITLE] = { "确认安装", "Confirm installation" },
    [S_CONFIRM_RESTORE] = { "确认恢复 Android", "Confirm restoring Android" },
    [S_ERASE] = { "将清空", "Will be erased" },
    [S_KEEP] = { "保留", "Kept" },
    [S_SIZES] = { "分配：%s", "Sizes: %s" },
    [S_LINUX_LATER] = { "Ubuntu：预留分区，之后用小米平板 8 Pro Linux 项目安装\n" LINUX_URL,
                        "Ubuntu: partitions reserved; install it later with the Xiaomi Pad 8 Pro Linux project\n" LINUX_URL },
    [S_MINUTES] = { "预计约 %d 分钟", "About %d min" },
    [S_HOLD] = { "按住 2 秒开始", "Hold 2 s to start" },
    [S_STARTING] = { "正在开始…", "Starting…" },
    [S_INSTALLING] = { "正在安装", "Installing" },
    [S_UPDATING] = { "正在更新", "Updating" },
    [S_RESTORING] = { "正在恢复 Android", "Restoring Android" },
    [S_ETA_MIN] = { "剩余约 %d 分钟", "About %d min left" },
    [S_ETA_LESS] = { "剩余不到 1 分钟", "Less than a minute left" },
    [S_CHARGER] = { "请接上充电器，完成前不要关机。", "Keep the charger connected and do not power off until it finishes." },
    [S_DONE] = { "安装完成", "Installation complete" },
    [S_RESTORED] = { "已恢复 Android", "Android restored" },
    [S_REBOOT] = { "重启进入 macOS", "Restart into macOS" },
    [S_REBOOT_ANDROID] = { "重启进入 Android", "Restart into Android" },
    [S_REBOOT_IN] = { "%d 秒后自动重启", "Restarting in %d s" },
    [S_UNMARKED] = { "没能把 A 槽标记为“启动成功”。平板照常启动；以后如果停在 fastboot，在电脑上运行：\n"
                     "fastboot --set-active=a\nfastboot reboot",
                     "Slot A could not be marked as started successfully. The tablet starts as usual; if it later stops "
                     "in fastboot, run on a computer:\nfastboot --set-active=a\nfastboot reboot" },
    [S_ERR_TITLE] = { "安装没有完成", "Installation did not finish" },
    [S_ERR_STEP] = { "停在：%s", "Stopped at: %s" },
    [S_ERR_HELP_LOG] = { "请到 " REPO_URL "/issues 提 Issue，并附上 ESP 分区里的 %s。",
                         "Please open an issue at " REPO_URL "/issues and attach %s from the ESP partition." },
    [S_ERR_HELP] = { "请到 " REPO_URL "/issues 提 Issue，写上上面的原因。",
                     "Please open an issue at " REPO_URL "/issues with the reason above." },
    [S_RETRY] = { "重试", "Try again" },
    [S_POWEROFF] = { "关机", "Power off" },
};

struct name { const char *id, *zh, *en; };

static const struct name SYSTEM_NAMES[] = {
    { "android", "HyperOS", "HyperOS" }, { "linux", "Ubuntu", "Ubuntu" },
    { "macos", "macOS", "macOS" }, { NULL, NULL, NULL },
};
static const struct name DATA_NAMES[] = {
    { "android_data", "Android 的应用和数据", "Android apps and data" },
    { "android_system", "HyperOS 系统", "The HyperOS system" },
    { "macos_data", "macOS 的全部数据", "All macOS data" },
    { "linux_data", "Ubuntu 的全部数据", "All Ubuntu data" },
    { "all", "这台平板上的全部数据", "Everything on this tablet" },
    { NULL, NULL, NULL },
};
static const struct name STEP_NAMES[] = {
    { "check", "检查设备与冷备份", "Check tablet and back up" },
    { "partition", "分区规划与写入", "Partition storage" },
    { "download", "读取或下载系统镜像", "Load or download images" },
    { "assemble", "注入三码与组装系统盘", "Personalize and assemble" },
    { "boot", "部署多系统启动菜单", "Install multi-OS boot menu" },
    { NULL, NULL, NULL },
};
static const struct name MODE_NAMES[] = {
    { "update", "更新到 %s", "Update to %s" }, { "reinstall-macos", "重装 macOS", "Reinstall macOS" },
    { "install", "全新安装", "Clean install" }, { "restore-android", "恢复 Android", "Restore Android" },
    { NULL, NULL, NULL },
};
static const struct name MODE_NOTES[] = {
    { "update", "保留全部个人数据与三码，只更新内核、驱动和启动组件", "Keeps all data and identity; updates kernel and boot files" },
    { "reinstall-macos", "清空 macOS，HyperOS 和 Ubuntu 保持不动", "Erases macOS; HyperOS and Ubuntu stay" },
    { "install", "重新选择系统布局，按所选布局重新分配空间", "Choose a layout again; erases what the layout replaces" },
    { "restore-android", "移除 macOS，还原原厂分区表与 HyperOS 引导", "Removes macOS and restores stock HyperOS layout" },
    { NULL, NULL, NULL },
};
static const struct name REGION_NAMES[] = {
    { "zh_CN", "简体中文 · 中国大陆", NULL }, { "zh_TW", "繁體中文 · 台灣", NULL },
    { "en_US", "English · US", NULL }, { "en_GB", "English · UK", NULL },
    { "ja_JP", "日本語 · 日本", NULL }, { "ko_KR", "한국어 · 대한민국", NULL }, { NULL, NULL, NULL },
};

static int lang;

#define T(s) STR[s][lang]

static const char *name_of(const struct name *t, const char *id)
{
    if (!id)
        return "";
    for (; t->id; t++)
        if (!strcmp(t->id, id))
            return (lang && t->en) ? t->en : t->zh;
    return id;
}

/* ---- JSON ---- */

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static void send_action(const char *action, const char *k1, const char *v1, const char *k2, const char *v2)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", action);
    if (k1)
        cJSON_AddStringToObject(m, k1, v1 ? v1 : "");
    if (k2)
        cJSON_AddStringToObject(m, k2, v2 ? v2 : "");
    ui_send(m);
}

/* ---- widgets ---- */

enum { F32, F40, F48, F58, F84, F112, F260, F_COUNT };
static const int FONT_PX[F_COUNT] = { 32, 40, 48, 58, 84, 112, 260 };
static lv_font_t *font[F_COUNT];

static lv_obj_t *root;

static lv_obj_t *bare(lv_obj_t *p)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    return o;
}

static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h, int32_t bg, int32_t border, int bw, int radius)
{
    lv_obj_t *o = bare(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    if (bg >= 0) {
        lv_obj_set_style_bg_color(o, lv_color_hex((uint32_t)bg), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    if (border >= 0) {
        lv_obj_set_style_border_color(o, lv_color_hex((uint32_t)border), 0);
        lv_obj_set_style_border_width(o, bw, 0);
    }
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static lv_obj_t *stack(lv_obj_t *p, lv_flex_flow_t flow, int gap)
{
    lv_obj_t *o = bare(p);
    lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START,
                          flow == LV_FLEX_FLOW_ROW ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(o, gap, 0);
    lv_obj_set_style_pad_column(o, gap, 0);
    return o;
}

static lv_obj_t *text(lv_obj_t *p, const char *s, int f, uint32_t color, int width)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, font[f], 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    if (width > 0) {
        lv_obj_set_width(l, width);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    }
    return l;
}

static lv_obj_t *button(lv_obj_t *p, int w, int h, const char *s, int primary, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = box(p, 0, 0, w, h, primary ? C_FG : C_IDLE, primary ? -1 : C_BDR, 2, 22);
    lv_obj_set_clickable(b, true);
    lv_obj_set_style_bg_color(b, lv_color_hex(primary ? C_PRESSED : C_SEL), LV_STATE_PRESSED);
    lv_obj_t *l = text(b, s, F48, primary ? C_BG : C_FG, 0);
    lv_obj_center(l);
    if (cb)
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

static void check(lv_obj_t *circle, int size)
{
    static lv_point_precise_t pts[3][3];
    int i = size > 100 ? 2 : size > 60 ? 1 : 0;
    pts[i][0] = (lv_point_precise_t){ size * 27 / 100, size * 52 / 100 };
    pts[i][1] = (lv_point_precise_t){ size * 44 / 100, size * 68 / 100 };
    pts[i][2] = (lv_point_precise_t){ size * 74 / 100, size * 35 / 100 };
    lv_obj_t *l = lv_line_create(circle);
    lv_line_set_points(l, pts[i], 3);
    lv_obj_set_style_line_width(l, size / 10 + 2, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(C_BG), 0);
    lv_obj_set_style_line_rounded(l, true, 0);
}

static void hline(lv_obj_t *p, int w)
{
    box(p, 0, 0, w, 2, C_BDR, -1, 0, 0);
}

static void frame(void)
{
    lv_obj_t *l = text(root, T(S_HEADER), F40, C_MUTED, 0);
    lv_obj_set_pos(l, M, 32);
    box(root, 0, 124, W, 2, C_BDR, -1, 0, 0);
    l = text(root, T(S_FOOTER), F40, C_MUTED, 0);
    lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -36);
}

/* ---- state ---- */

static cJSON *cur;
static char cur_screen[32];
static char sel_layout[64], sel_region[16];
#define FIELD_MAX 128
static char sel_ssid[128], tried_ssid[128], psk[FIELD_MAX], proxy[FIELD_MAX];
static char acc_user[FIELD_MAX], acc_pw[FIELD_MAX], acc_rep[FIELD_MAX];
static int psk_shown, kb_mode, typing_proxy, auto_login = 1, active_acc_idx;
static lv_obj_t *ta, *proxy_ta, *kb, *focused_field;
static lv_obj_t *username, *pw_field, *repeat_field;
static int countdown;
static lv_timer_t *done_timer;
static uint32_t hold_start;
static int hold_fired;
static lv_obj_t *hold_fill, *hold_label;

static void redraw(void);

static void on_action(lv_event_t *e)
{
    send_action(lv_event_get_user_data(e), NULL, NULL, NULL, NULL);
}

static void on_lang(lv_event_t *e)
{
    (void)e;
    lang ^= 1;
    send_action("lang", "value", lang ? "en" : "zh", NULL, NULL);
    redraw();
}

static void on_mode(lv_event_t *e)
{
    send_action("mode", "value", lv_event_get_user_data(e), NULL, NULL);
}

/* ---- welcome ---- */

static const char *systems_text(const cJSON *arr, char *buf, size_t n)
{
    buf[0] = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (!cJSON_IsString(it))
            continue;
        size_t len = strlen(buf);
        snprintf(buf + len, n - len, "%s%s", len ? " · " : "", name_of(SYSTEM_NAMES, it->valuestring));
    }
    return buf[0] ? buf : T(S_NONE);
}

static const char *layout_text(const char *id, char *buf, size_t n)
{
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s", id ? id : "");
    buf[0] = 0;
    for (char *save = NULL, *p = strtok_r(tmp, "-", &save); p; p = strtok_r(NULL, "-", &save)) {
        size_t len = strlen(buf);
        snprintf(buf + len, n - len, "%s%s", len ? " + " : "", name_of(SYSTEM_NAMES, p));
    }
    return buf;
}

static void device_row(lv_obj_t *card, const char *label, const char *value, uint32_t color)
{
    lv_obj_t *row = box(card, 0, 0, 1060, 114, -1, -1, 0, 0);
    lv_obj_t *l = text(row, label, F40, C_MUTED, 0);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    l = text(row, value, F48, color, 0);
    lv_obj_align(l, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void build_welcome(const cJSON *m)
{
    char a[256], b[256];
    const cJSON *dev = cJSON_GetObjectItemCaseSensitive(m, "device");
    const cJSON *installed = cJSON_GetObjectItemCaseSensitive(m, "installed");
    const cJSON *modes = cJSON_GetObjectItemCaseSensitive(m, "modes");
    const char *version = jstr(m, "version") ? jstr(m, "version") : "";
    const char *macos = jstr(m, "macos") ? jstr(m, "macos") : "";

    lv_obj_t *left = stack(root, LV_FLEX_FLOW_COLUMN, 22);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, M, 0);
    if (!cJSON_IsObject(installed)) {
        text(left, T(S_HERO), F112, C_FG, 1480);
        box(left, 0, 0, 1, 8, -1, -1, 0, 0);
        snprintf(a, sizeof a, "macOS %s", macos);
        text(left, a, F58, C_FG, 0);
        snprintf(a, sizeof a, T(S_PROJECT_VERSION), version);
        text(left, a, F40, C_MUTED, 0);
        box(left, 0, 0, 1, 80, -1, -1, 0, 0);
        lv_obj_t *row = stack(left, LV_FLEX_FLOW_ROW, 36);
        const cJSON *first = cJSON_GetArrayItem(modes, 0);
        button(row, 480, 140, T(S_START), 1, on_mode, (void *)(cJSON_IsString(first) ? first->valuestring : "install"));
        button(row, 340, 140, T(S_OTHER_LANG), 0, on_lang, NULL);
    } else {
        text(left, T(S_MAINTAIN), F112, C_FG, 1480);
        snprintf(a, sizeof a, T(S_INSTALLED), jstr(installed, "version") ? jstr(installed, "version") : "",
                 layout_text(jstr(installed, "layout"), b, sizeof b));
        text(left, a, F40, C_MUTED, 0);
        snprintf(a, sizeof a, T(S_THIS_RELEASE), version, macos);
        text(left, a, F40, C_MUTED, 0);
        box(left, 0, 0, 1, 20, -1, -1, 0, 0);
        const cJSON *it;
        cJSON_ArrayForEach(it, modes) {
            if (!cJSON_IsString(it))
                continue;
            lv_obj_t *card = box(left, 0, 0, 1440, 168, C_IDLE, C_BDR, 2, 22);
            lv_obj_set_clickable(card, true);
            lv_obj_set_style_bg_color(card, lv_color_hex(C_SEL), LV_STATE_PRESSED);
            lv_obj_set_style_border_color(card, lv_color_hex(C_BDR_SEL), LV_STATE_PRESSED);
            lv_obj_add_event_cb(card, on_mode, LV_EVENT_CLICKED, it->valuestring);
            snprintf(a, sizeof a, name_of(MODE_NAMES, it->valuestring), version);
            lv_obj_t *l = text(card, a, F58, C_FG, 0);
            lv_obj_set_pos(l, 48, 18);
            l = text(card, name_of(MODE_NOTES, it->valuestring), F40, C_MUTED, 0);
            lv_obj_set_pos(l, 48, 98);
        }
        box(left, 0, 0, 1, 8, -1, -1, 0, 0);
        button(left, 340, 120, T(S_OTHER_LANG), 0, on_lang, NULL);
    }

    lv_obj_t *card = box(root, 0, 0, 1140, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 30);
    lv_obj_set_style_pad_all(card, 38, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 0, 0);
    lv_obj_align(card, LV_ALIGN_RIGHT_MID, -M, 0);
    lv_obj_t *t = text(card, T(S_THIS_TABLET), F40, C_MUTED, 0);
    lv_obj_set_style_pad_bottom(t, 20, 0);
    snprintf(a, sizeof a, "%s · %s", T(S_PRODUCT), jstr(dev, "model") ? jstr(dev, "model") : "piano");
    device_row(card, T(S_MODEL), a, C_FG);
    hline(card, 1060);
    snprintf(a, sizeof a, "%d GB · %d GB", (int)jnum(dev, "ram_gb", 0), (int)jnum(dev, "disk_gb", 0));
    device_row(card, T(S_MEMORY), a, C_FG);
    hline(card, 1060);
    device_row(card, T(S_SYSTEMS), systems_text(cJSON_GetObjectItemCaseSensitive(dev, "systems"), b, sizeof b), C_FG);
    hline(card, 1060);
    int charging = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(dev, "charging"));
    snprintf(a, sizeof a, charging ? "%d%% · %s" : "%d%%", (int)jnum(dev, "battery", 0), T(S_CHARGING));
    device_row(card, T(S_BATTERY), a, C_FG);
    hline(card, 1060);
    int unlocked = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(dev, "unlocked"));
    device_row(card, T(S_BOOTLOADER), T(unlocked ? S_UNLOCKED : S_LOCKED), unlocked ? C_FG : C_AMBER);
}

/* ---- layouts ---- */

static uint32_t part_color(const char *id)
{
    if (id && !strcmp(id, "macos"))
        return C_BDR_SEL;
    if (id && !strcmp(id, "android"))
        return C_MUTED;
    if (id && !strcmp(id, "linux"))
        return 0x545A66;
    return 0x3A3F4A;
}

static void on_layout(lv_event_t *e)
{
    snprintf(sel_layout, sizeof sel_layout, "%s", (const char *)lv_event_get_user_data(e));
    redraw();
}

static void on_region(lv_event_t *e)
{
    snprintf(sel_region, sizeof sel_region, "%s", (const char *)lv_event_get_user_data(e));
    redraw();
}

static void on_layout_go(lv_event_t *e)
{
    (void)e;
    send_action("layout", "id", sel_layout, "region", sel_region);
}

static void build_layouts(const cJSON *m)
{
    char a[256], b[128];
    lv_obj_t *l = text(root, T(S_LAYOUT_TITLE), F84, C_FG, 0);
    lv_obj_set_pos(l, M, 165);

    int i = 0;
    const cJSON *opt;
    cJSON_ArrayForEach(opt, cJSON_GetObjectItemCaseSensitive(m, "options")) {
        const char *id = jstr(opt, "id");
        if (!id || i >= 4)
            continue;
        int sel = !strcmp(id, sel_layout);
        int cw = 1400, ch = 440;
        lv_obj_t *card = box(root, M + (i % 2) * (cw + 80), 315 + (i / 2) * (ch + 44), cw, ch,
                             sel ? C_SEL : C_IDLE, sel ? C_BDR_SEL : C_BDR, sel ? 5 : 2, 28);
        lv_obj_set_clickable(card, true);
        lv_obj_add_event_cb(card, on_layout, LV_EVENT_CLICKED, (void *)id);
        l = text(card, layout_text(id, b, sizeof b), F58, C_FG, 0);
        lv_obj_set_pos(l, 56, 44);

        const cJSON *parts = cJSON_GetObjectItemCaseSensitive(opt, "parts"), *p;
        double total = 0;
        a[0] = 0;
        cJSON_ArrayForEach(p, parts) {
            const cJSON *v = cJSON_GetArrayItem(p, 1);
            double gb = cJSON_IsNumber(v) ? v->valuedouble : 0;
            total += gb;
            size_t len = strlen(a);
            const cJSON *pid = cJSON_GetArrayItem(p, 0);
            snprintf(a + len, sizeof a - len, "%s%s %d GB", len ? "  ·  " : "",
                     name_of(SYSTEM_NAMES, cJSON_IsString(pid) ? pid->valuestring : "?"), (int)gb);
        }
        l = text(card, a, F40, C_MUTED, 0);
        lv_obj_set_pos(l, 56, 148);

        int bw = cw - 112, x = 0, n = cJSON_GetArraySize(parts), k = 0;
        lv_obj_t *bar = box(card, 56, ch - 56 - 56, bw, 56, C_WELL, -1, 0, 28);
        lv_obj_set_style_clip_corner(bar, true, 0);
        cJSON_ArrayForEach(p, parts) {
            const cJSON *pid = cJSON_GetArrayItem(p, 0), *gb = cJSON_GetArrayItem(p, 1);
            int w = (++k == n || total <= 0) ? bw - x : (int)(bw * (cJSON_IsNumber(gb) ? gb->valuedouble : 0) / total);
            if (w > 8)
                box(bar, x, 0, w - (k == n ? 0 : 6), 56, part_color(cJSON_IsString(pid) ? pid->valuestring : NULL), -1, 0, 0);
            x += w;
        }
        i++;
    }

    l = text(root, T(S_REGION), F40, C_MUTED, 0);
    lv_obj_set_pos(l, M, 1300);
    lv_obj_t *row = stack(root, LV_FLEX_FLOW_ROW, 22);
    lv_obj_set_pos(row, M, 1370);
    const cJSON *r;
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(m, "regions")) {
        if (!cJSON_IsString(r))
            continue;
        int sel = !strcmp(r->valuestring, sel_region);
        lv_obj_t *chip = box(row, 0, 0, LV_SIZE_CONTENT, 116, sel ? C_SEL : C_IDLE, sel ? C_BDR_SEL : C_BDR, sel ? 4 : 2, 58);
        lv_obj_set_style_pad_hor(chip, 38, 0);
        lv_obj_set_clickable(chip, true);
        lv_obj_add_event_cb(chip, on_region, LV_EVENT_CLICKED, r->valuestring);
        lv_obj_center(text(chip, name_of(REGION_NAMES, r->valuestring), F40, sel ? C_FG : C_MUTED, 0));
    }

    lv_obj_t *bk = button(root, 340, 136, T(S_BACK), 0, on_action, "back");
    lv_obj_set_pos(bk, M, 1780);
    lv_obj_t *go = button(root, 520, 136, T(S_CONTINUE), 1, on_layout_go, NULL);
    lv_obj_set_pos(go, W - M - 520, 1780);
}

/* ---- keyboard + wifi + account ---- */

#define KB_LOWER 0
#define KB_UPPER 1
#define KB_SYMBOL 2

static const char *const KB_MAP[3][50] = {
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
      "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
      "a", "s", "d", "f", "g", "h", "j", "k", "l", "\n",
      "⇧", "z", "x", "c", "v", "b", "n", "m", "←", "\n",
      "#+=", " ", ".", "-", "_", "" },
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
      "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
      "A", "S", "D", "F", "G", "H", "J", "K", "L", "\n",
      "⇧", "Z", "X", "C", "V", "B", "N", "M", "←", "\n",
      "#+=", " ", ".", "-", "_", "" },
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
      "!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "\n",
      "-", "_", "=", "+", "[", "]", "{", "}", ";", ":", "\n",
      "'", "\"", ",", ".", "/", "?", "\\", "|", "~", "←", "\n",
      "ABC", " ", "<", ">", "`", "" },
};
#define WD(n) ((lv_buttonmatrix_ctrl_t)(n))
static const lv_buttonmatrix_ctrl_t KB_CTRL[3][45] = {
    { WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(3), WD(2), WD(2), WD(2), WD(2), WD(2), WD(2), WD(2), WD(3),
      WD(2), WD(7), WD(1), WD(1), WD(1) },
    { WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(3) | LV_BUTTONMATRIX_CTRL_CHECKED, WD(2), WD(2), WD(2), WD(2), WD(2), WD(2), WD(2), WD(3),
      WD(2), WD(7), WD(1), WD(1), WD(1) },
    { WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1), WD(1),
      WD(2), WD(7), WD(1), WD(1), WD(1) },
};

static void on_key(lv_event_t *e)
{
    lv_obj_t *bm = lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(bm);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE || !focused_field)
        return;
    const char *k = lv_buttonmatrix_get_button_text(bm, id);
    if (!k)
        return;
    if (!strcmp(k, "⇧"))
        kb_mode = kb_mode == KB_UPPER ? KB_LOWER : KB_UPPER;
    else if (!strcmp(k, "#+="))
        kb_mode = KB_SYMBOL;
    else if (!strcmp(k, "ABC"))
        kb_mode = KB_LOWER;
    else if (!strcmp(k, "←"))
        lv_textarea_delete_char(focused_field);
    else
        lv_textarea_add_text(focused_field, k);
    lv_buttonmatrix_set_map(bm, KB_MAP[kb_mode]);
    lv_buttonmatrix_set_ctrl_map(bm, KB_CTRL[kb_mode]);
}

static void on_field_text(lv_event_t *e)
{
    snprintf(lv_event_get_user_data(e), FIELD_MAX, "%s", lv_textarea_get_text(lv_event_get_target(e)));
}

static void on_field_tap(lv_event_t *e)
{
    if (focused_field)
        lv_obj_remove_state(focused_field, LV_STATE_FOCUSED);
    focused_field = lv_event_get_target(e);
    lv_obj_add_state(focused_field, LV_STATE_FOCUSED);
    typing_proxy = (focused_field == proxy_ta);
    if (focused_field == username)
        active_acc_idx = 0;
    else if (focused_field == pw_field)
        active_acc_idx = 1;
    else if (focused_field == repeat_field)
        active_acc_idx = 2;
}

static lv_obj_t *field(int x, int y, int w, char *buf, int focused)
{
    lv_obj_t *t = lv_textarea_create(root);
    lv_obj_set_pos(t, x, y);
    lv_obj_set_size(t, w, 128);
    lv_textarea_set_one_line(t, true);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_set_style_text_font(t, font[F48], 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_FG), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_MUTED), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(t, lv_color_hex(C_WELL), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(C_BDR), 0);
    lv_obj_set_style_border_width(t, 2, 0);
    lv_obj_set_style_radius(t, 22, 0);
    lv_obj_set_style_pad_hor(t, 32, 0);
    lv_obj_set_style_pad_ver(t, 30, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(C_FG), LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_width(t, 4, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_side(t, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_anim_duration(t, 500, LV_PART_CURSOR);
    if (buf) {
        lv_textarea_set_text(t, buf);
        lv_obj_add_event_cb(t, on_field_text, LV_EVENT_VALUE_CHANGED, buf);
    }
    if (focused) {
        focused_field = t;
        lv_obj_add_state(t, LV_STATE_FOCUSED);
    }
    lv_obj_add_event_cb(t, on_field_tap, LV_EVENT_CLICKED, NULL);
    return t;
}

static void on_ssid(lv_event_t *e)
{
    const char *s = lv_event_get_user_data(e);
    if (strcmp(s, sel_ssid))
        psk[0] = 0;
    snprintf(sel_ssid, sizeof sel_ssid, "%s", s);
    redraw();
}

static void on_show(lv_event_t *e)
{
    (void)e;
    psk_shown ^= 1;
    redraw();
}

static void on_connect(lv_event_t *e)
{
    (void)e;
    if (!sel_ssid[0])
        return;
    snprintf(tried_ssid, sizeof tried_ssid, "%s", sel_ssid);
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", "wifi_connect");
    cJSON_AddStringToObject(m, "ssid", sel_ssid);
    cJSON_AddStringToObject(m, "psk", psk);
    cJSON_AddStringToObject(m, "proxy", proxy);
    ui_send(m);
}

static void signal_bars(lv_obj_t *p, int level)
{
    for (int i = 0; i < 4; i++)
        box(p, 44 + i * 16, 76 - (i + 1) * 13, 11, (i + 1) * 13, i < level ? C_FG : C_BDR, -1, 0, 3);
}

static void keyboard(void)
{
    kb = lv_buttonmatrix_create(root);
    lv_obj_set_pos(kb, M, 1080);
    lv_obj_set_size(kb, W - 2 * M, 900);
    lv_obj_set_style_pad_all(kb, 0, 0);
    lv_obj_set_style_pad_row(kb, 20, 0);
    lv_obj_set_style_pad_column(kb, 20, 0);
    lv_obj_set_style_bg_opa(kb, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(kb, 0, 0);
    lv_obj_set_style_bg_color(kb, lv_color_hex(C_IDLE), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_border_color(kb, lv_color_hex(C_BDR), LV_PART_ITEMS);
    lv_obj_set_style_border_width(kb, 2, LV_PART_ITEMS);
    lv_obj_set_style_radius(kb, 18, LV_PART_ITEMS);
    lv_obj_set_style_text_font(kb, font[F58], LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, lv_color_hex(C_FG), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, lv_color_hex(C_SEL), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(kb, lv_color_hex(C_FG), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(kb, lv_color_hex(C_BG), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_buttonmatrix_set_map(kb, KB_MAP[kb_mode]);
    lv_buttonmatrix_set_ctrl_map(kb, KB_CTRL[kb_mode]);
    lv_obj_add_event_cb(kb, on_key, LV_EVENT_VALUE_CHANGED, NULL);
}

static void build_wifi(const cJSON *m)
{
    char a[256];
    const char *connecting = jstr(m, "connecting");
    const char *error = jstr(m, "error");
    if (connecting)
        snprintf(sel_ssid, sizeof sel_ssid, "%s", connecting);

    lv_obj_t *l = text(root, T(S_WIFI_TITLE), F84, C_FG, 0);
    lv_obj_set_pos(l, M, 160);
    snprintf(a, sizeof a, T(S_WIFI_NEED), jnum(m, "download_gib", 0));
    l = text(root, a, F40, C_MUTED, 0);
    lv_obj_set_pos(l, M, 280);
    lv_obj_t *scan = button(root, 280, 110, T(S_SCAN), 0, on_action, "wifi_scan");
    lv_obj_set_pos(scan, M + 1380 - 280, 170);

    lv_obj_t *list = box(root, M, 370, 1380, 660, C_IDLE, C_BDR, 2, 26);
    lv_obj_set_scrollable(list, true);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_style_pad_all(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 8, 0);
    const cJSON *nets = cJSON_GetObjectItemCaseSensitive(m, "networks"), *n;
    if (cJSON_GetArraySize(nets) == 0)
        lv_obj_center(text(list, T(S_NO_NETWORKS), F40, C_MUTED, 0));
    cJSON_ArrayForEach(n, nets) {
        const char *ssid = jstr(n, "ssid");
        if (!ssid)
            continue;
        int sel = !strcmp(ssid, sel_ssid);
        lv_obj_t *row = box(list, 0, 0, 1348, 116, sel ? C_SEL : -1, sel ? C_BDR_SEL : -1, 3, 18);
        lv_obj_set_clickable(row, true);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_SEL), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(row, on_ssid, LV_EVENT_CLICKED, (void *)ssid);
        signal_bars(row, (int)jnum(n, "signal", 0));
        l = text(row, ssid, F48, C_FG, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(l, 980);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 148, 0);
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(n, "secure")))
            lv_obj_align(text(row, T(S_OPEN), F40, C_MUTED, 0), LV_ALIGN_RIGHT_MID, -32, 0);
    }

    int rx = 1640, rw = W - M - rx;
    l = text(root, T(S_NETWORK), F40, C_MUTED, 0);
    lv_obj_set_pos(l, rx, 165);
    l = text(root, sel_ssid[0] ? sel_ssid : T(S_PICK_NETWORK), F58, sel_ssid[0] ? C_FG : C_MUTED, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(l, rw);
    lv_obj_set_pos(l, rx, 220);
    l = text(root, T(S_PASSWORD), F40, C_MUTED, 0);
    lv_obj_set_pos(l, rx, 325);
    ta = field(rx, 385, rw - 280, psk, !typing_proxy);
    lv_textarea_set_password_bullet(ta, "•");
    lv_textarea_set_password_mode(ta, !psk_shown);
    lv_obj_t *show = button(root, 260, 128, T(psk_shown ? S_HIDE : S_SHOW), 0, on_show, NULL);
    lv_obj_set_pos(show, W - M - 260, 385);
    l = text(root, T(S_PROXY), F40, C_MUTED, 0);
    lv_obj_set_pos(l, rx, 545);
    proxy_ta = field(rx, 605, rw, proxy, typing_proxy);
    lv_textarea_set_placeholder_text(proxy_ta, T(S_PROXY_HINT));

    lv_obj_t *go = button(root, rw, 136, T(S_CONNECT), 1, on_connect, NULL);
    lv_obj_set_pos(go, rx, 770);
    if (!sel_ssid[0] || connecting)
        lv_obj_set_style_bg_opa(go, LV_OPA_40, 0);
    if (connecting)
        snprintf(a, sizeof a, T(S_CONNECTING), connecting);
    else if (error && !strcmp(sel_ssid, tried_ssid))
        snprintf(a, sizeof a, "%s", !strcmp(error, "auth") ? T(S_ERR_AUTH) : !strcmp(error, "dhcp") ? T(S_ERR_DHCP) :
                                     !strcmp(error, "dns") ? T(S_ERR_DNS) : !strcmp(error, "proxy") ? T(S_ERR_PROXY) :
                                     !strcmp(error, "timeout") ? T(S_ERR_TIMEOUT) : error);
    else
        a[0] = 0;
    l = text(root, a, F40, connecting ? C_FG : C_AMBER, rw);
    lv_obj_set_pos(l, rx, 935);

    keyboard();
}

static void on_toggle_autologin(lv_event_t *e)
{
    (void)e;
    auto_login ^= 1;
    redraw();
}

static void on_default_account(lv_event_t *e)
{
    (void)e;
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", "default_account");
    cJSON_AddBoolToObject(m, "auto_login", auto_login);
    ui_send(m);
}

static void on_account(lv_event_t *e)
{
    (void)e;
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", "account");
    cJSON_AddStringToObject(m, "user", lv_textarea_get_text(username));
    cJSON_AddStringToObject(m, "password", lv_textarea_get_text(pw_field));
    cJSON_AddStringToObject(m, "confirm", lv_textarea_get_text(repeat_field));
    cJSON_AddBoolToObject(m, "auto_login", auto_login);
    ui_send(m);
}

static void build_account(const cJSON *m)
{
    const char *error = jstr(m, "error");
    int right = 1640, width = W - M - right;

    lv_obj_set_pos(text(root, T(S_ACCOUNT), F84, C_FG, 0), M, 165);
    lv_obj_set_pos(text(root, T(S_DEFAULT_HINT), F58, C_FG, 0), M, 320);
    lv_obj_set_pos(text(root, T(S_PUBLIC), F40, C_AMBER, 1340), M, 410);

    lv_obj_t *al = box(root, M, 555, 760, 128, auto_login ? C_SEL : C_IDLE, auto_login ? C_BDR_SEL : C_BDR,
                       auto_login ? 4 : 2, 22);
    lv_obj_set_clickable(al, true);
    lv_obj_add_event_cb(al, on_toggle_autologin, LV_EVENT_CLICKED, NULL);
    lv_obj_center(text(al, T(auto_login ? S_AUTOLOGIN_ON : S_AUTOLOGIN_OFF), F48, C_FG, 0));

    lv_obj_t *def_btn = button(root, 760, 128, T(S_DEFAULT), 0, on_default_account, NULL);
    lv_obj_set_pos(def_btn, M, 715);
    lv_obj_t *bk_btn = button(root, 340, 128, T(S_BACK), 0, on_action, "back");
    lv_obj_set_pos(bk_btn, M, 885);

    username = field(right, 170, width, acc_user, active_acc_idx == 0);
    pw_field = field(right, 330, width, acc_pw, active_acc_idx == 1);
    repeat_field = field(right, 490, width, acc_rep, active_acc_idx == 2);
    lv_textarea_set_placeholder_text(username, T(S_USER));
    lv_textarea_set_placeholder_text(pw_field, T(S_PASSWORD));
    lv_textarea_set_placeholder_text(repeat_field, T(S_REPEAT));
    lv_textarea_set_password_mode(pw_field, true);
    lv_textarea_set_password_mode(repeat_field, true);
    if (error)
        lv_obj_set_pos(text(root, T(!strcmp(error, "user") ? S_BAD_USER :
                                    !strcmp(error, "reserved") ? S_RESERVED : S_BAD_PASSWORD),
                            F40, C_AMBER, width), right, 650);
    lv_obj_t *go_btn = button(root, width, 128, T(S_CONTINUE), 1, on_account, NULL);
    lv_obj_set_pos(go_btn, right, 885);
    keyboard();
}

/* ---- confirm ---- */

static void hold_tick(lv_timer_t *t)
{
    (void)t;
    if (!hold_fill || hold_fired || !hold_start)
        return;
    uint32_t e = lv_tick_elaps(hold_start);
    int32_t full = lv_obj_get_width(lv_obj_get_parent(hold_fill));
    lv_obj_set_width(hold_fill, (int32_t)((int64_t)full * (e > 2000 ? 2000 : e) / 2000));
    if (e >= 2000) {
        hold_fired = 1;
        lv_label_set_text(hold_label, T(S_STARTING));
        send_action("confirm", NULL, NULL, NULL, NULL);
    }
}

static void on_hold(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (hold_fired)
        return;
    if (c == LV_EVENT_PRESSED) {
        hold_start = lv_tick_get();
        if (!hold_start)
            hold_start = 1;
    } else {
        hold_start = 0;
        lv_obj_set_width(hold_fill, 0);
    }
}

static int reserves_linux(const cJSON *m)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(m, "reserved"))
        if (cJSON_IsString(it) && !strcmp(it->valuestring, "linux"))
            return 1;
    return 0;
}

static void list_items(lv_obj_t *p, const cJSON *arr, uint32_t color)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) if (cJSON_IsString(it)) {
        char a[160];
        snprintf(a, sizeof a, "•  %s", name_of(DATA_NAMES, it->valuestring));
        text(p, a, F48, color, 0);
    }
}

static int mode_is(const cJSON *m, const char *mode)
{
    const char *s = jstr(m, "mode");
    return s && !strcmp(s, mode);
}

static void build_confirm(const cJSON *m)
{
    char a[256];
    lv_obj_t *card = box(root, 0, 0, 1840, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 36);
    lv_obj_set_style_pad_all(card, 80, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 20, 0);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 10);
    text(card, T(mode_is(m, "restore-android") ? S_CONFIRM_RESTORE : S_CONFIRM_TITLE), F84, C_FG, 0);
    box(card, 0, 0, 1, 14, -1, -1, 0, 0);
    const cJSON *erase = cJSON_GetObjectItemCaseSensitive(m, "erase");
    if (cJSON_GetArraySize(erase)) {
        text(card, T(S_ERASE), F40, C_AMBER, 0);
        list_items(card, erase, C_AMBER);
        box(card, 0, 0, 1, 10, -1, -1, 0, 0);
    }
    const cJSON *keep = cJSON_GetObjectItemCaseSensitive(m, "keep");
    if (cJSON_GetArraySize(keep)) {
        text(card, T(S_KEEP), F40, C_MUTED, 0);
        list_items(card, keep, C_FG);
        box(card, 0, 0, 1, 10, -1, -1, 0, 0);
    }
    char sizes[256] = "";
    const cJSON *p;
    cJSON_ArrayForEach(p, cJSON_GetObjectItemCaseSensitive(m, "sizes")) {
        const cJSON *id = cJSON_GetArrayItem(p, 0), *gb = cJSON_GetArrayItem(p, 1);
        size_t len = strlen(sizes);
        snprintf(sizes + len, sizeof sizes - len, "%s%s %d GB", len ? "  ·  " : "",
                 name_of(SYSTEM_NAMES, cJSON_IsString(id) ? id->valuestring : "?"), cJSON_IsNumber(gb) ? gb->valueint : 0);
    }
    if (*sizes) {
        snprintf(a, sizeof a, T(S_SIZES), sizes);
        text(card, a, F40, C_MUTED, 0);
    }
    if (reserves_linux(m))
        text(card, T(S_LINUX_LATER), F40, C_MUTED, 1680);
    snprintf(a, sizeof a, T(S_MINUTES), (int)jnum(m, "minutes", 0));
    text(card, a, F40, C_MUTED, 0);
    box(card, 0, 0, 1, 44, -1, -1, 0, 0);

    lv_obj_t *row = box(card, 0, 0, 1680, 140, -1, -1, 0, 0);
    lv_obj_t *bk = button(row, 380, 140, T(S_BACK), 0, on_action, "back");
    lv_obj_align(bk, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *hold = box(row, 0, 0, 780, 140, C_FG, -1, 0, 22);
    lv_obj_align(hold, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_clip_corner(hold, true, 0);
    lv_obj_set_clickable(hold, true);
    hold_fill = box(hold, 0, 0, 0, 140, C_AMBER, -1, 0, 0);
    lv_obj_set_clickable(hold_fill, false);
    hold_label = text(hold, T(hold_fired ? S_STARTING : S_HOLD), F48, C_BG, 0);
    lv_obj_center(hold_label);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_PRESS_LOST, NULL);
}

/* ---- progress ---- */

static lv_obj_t *pg_pct, *pg_eta, *pg_bar, *pg_steps;

static void step_icon(lv_obj_t *row, const char *state)
{
    if (!strcmp(state, "done")) {
        lv_obj_t *c = box(row, 0, 0, 68, 68, C_FG, -1, 0, 34);
        lv_obj_align(c, LV_ALIGN_LEFT_MID, 0, 0);
        check(c, 68);
    } else if (!strcmp(state, "active")) {
        lv_obj_t *c = box(row, 0, 0, 68, 68, -1, C_FG, 5, 34);
        lv_obj_align(c, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t *d = box(c, 0, 0, 26, 26, C_FG, -1, 0, 13);
        lv_obj_center(d);
    } else {
        lv_obj_t *c = box(row, 0, 0, 68, 68, -1, C_BDR, 4, 34);
        lv_obj_align(c, LV_ALIGN_LEFT_MID, 0, 0);
    }
}

static void fill_steps(const cJSON *m)
{
    lv_obj_clean(pg_steps);
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItemCaseSensitive(m, "steps")) {
        const char *state = jstr(s, "state") ? jstr(s, "state") : "pending";
        lv_obj_t *row = box(pg_steps, 0, 0, 1100, 144, -1, -1, 0, 0);
        step_icon(row, state);
        int pending = strcmp(state, "done") && strcmp(state, "active");
        lv_obj_t *l = text(row, name_of(STEP_NAMES, jstr(s, "id")), F48, pending ? C_MUTED : C_FG, 0);
        double total = jnum(s, "total_bytes", -1);
        if (!strcmp(state, "active") && total > 0) {
            char a[128], r[48] = "";
            double gib = 1024.0 * 1024 * 1024, rate = jnum(s, "rate_bps", -1);
            if (rate >= 1e6)
                snprintf(r, sizeof r, "  ·  %.0f MB/s", rate / 1e6);
            else if (rate >= 0)
                snprintf(r, sizeof r, "  ·  %.0f KB/s", rate / 1e3);
            snprintf(a, sizeof a, "%.1f / %.1f GiB%s", jnum(s, "done_bytes", 0) / gib, total / gib, r);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 112, -28);
            lv_obj_align(text(row, a, F40, C_MUTED, 0), LV_ALIGN_LEFT_MID, 112, 32);
        } else {
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 112, 0);
        }
    }
}

static void update_progress(const cJSON *m)
{
    char a[128];
    int pct = (int)jnum(m, "percent", 0);
    snprintf(a, sizeof a, "%d%%", pct);
    lv_label_set_text(pg_pct, a);
    lv_bar_set_value(pg_bar, pct, LV_ANIM_OFF);
    double eta = jnum(m, "eta_s", -1);
    if (eta < 0)
        a[0] = 0;
    else if (eta < 60)
        snprintf(a, sizeof a, "%s", T(S_ETA_LESS));
    else
        snprintf(a, sizeof a, T(S_ETA_MIN), (int)((eta + 59) / 60));
    lv_label_set_text(pg_eta, a);
    fill_steps(m);
}

static void build_progress(const cJSON *m)
{
    int title = mode_is(m, "restore-android") ? S_RESTORING : mode_is(m, "update") ? S_UPDATING : S_INSTALLING;
    lv_obj_t *left = stack(root, LV_FLEX_FLOW_COLUMN, 22);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, M, 0);
    text(left, T(title), F48, C_MUTED, 0);
    pg_pct = text(left, "", F260, C_FG, 0);
    pg_eta = text(left, "", F48, C_MUTED, 0);
    box(left, 0, 0, 1, 32, -1, -1, 0, 0);
    pg_bar = lv_bar_create(left);
    lv_obj_set_size(pg_bar, 1340, 22);
    lv_bar_set_range(pg_bar, 0, 100);
    lv_obj_set_style_radius(pg_bar, 11, 0);
    lv_obj_set_style_radius(pg_bar, 11, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(pg_bar, lv_color_hex(C_WELL), 0);
    lv_obj_set_style_bg_opa(pg_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(pg_bar, lv_color_hex(C_FG), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(pg_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    box(left, 0, 0, 1, 48, -1, -1, 0, 0);
    lv_obj_t *hint = box(left, 0, 0, 1340, LV_SIZE_CONTENT, -1, C_AMBER, 2, 22);
    lv_obj_set_style_pad_all(hint, 36, 0);
    text(hint, T(S_CHARGER), F40, C_AMBER, 1264);

    pg_steps = box(root, 0, 0, 1196, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 30);
    lv_obj_set_style_pad_all(pg_steps, 46, 0);
    lv_obj_set_flex_flow(pg_steps, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(pg_steps, 8, 0);
    lv_obj_align(pg_steps, LV_ALIGN_RIGHT_MID, -M, 0);
    update_progress(m);
}

/* ---- done ---- */

static void done_tick(lv_timer_t *t)
{
    (void)t;
    if (strcmp(cur_screen, "done") || countdown <= 0)
        return;
    if (--countdown == 0)
        send_action("reboot", NULL, NULL, NULL, NULL);
    redraw();
}

static void on_reboot(lv_event_t *e)
{
    (void)e;
    countdown = 0;
    send_action("reboot", NULL, NULL, NULL, NULL);
}

static void build_done(const cJSON *m)
{
    char a[128];
    int restored = mode_is(m, "restore-android");
    lv_obj_t *col = stack(root, LV_FLEX_FLOW_COLUMN, 34);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_center(col);
    lv_obj_t *c = box(col, 0, 0, 180, 180, C_FG, -1, 0, 90);
    check(c, 180);
    box(col, 0, 0, 1, 16, -1, -1, 0, 0);
    text(col, T(restored ? S_RESTORED : S_DONE), F112, C_FG, 0);
    if (countdown > 0) {
        snprintf(a, sizeof a, T(S_REBOOT_IN), countdown);
        text(col, a, F48, C_MUTED, 0);
    }
    if (reserves_linux(m)) {
        lv_obj_t *l = text(col, T(S_LINUX_LATER), F40, C_MUTED, 2200);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "unmarked"))) {
        lv_obj_t *l = text(col, T(S_UNMARKED), F40, C_AMBER, 2200);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    box(col, 0, 0, 1, 48, -1, -1, 0, 0);
    button(col, 680, 140, T(restored ? S_REBOOT_ANDROID : S_REBOOT), 1, on_reboot, NULL);
}

/* ---- error ---- */

static void build_error(const cJSON *m)
{
    char a[512];
    lv_obj_t *card = box(root, 0, 0, 2100, LV_SIZE_CONTENT, C_IDLE, C_BDR, 2, 36);
    lv_obj_set_style_pad_all(card, 84, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 24, 0);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 10);
    text(card, T(S_ERR_TITLE), F84, C_FG, 0);
    snprintf(a, sizeof a, T(S_ERR_STEP), name_of(STEP_NAMES, jstr(m, "step")));
    text(card, a, F48, C_AMBER, 0);
    const char *detail = jstr(m, "detail");
    if (detail && *detail) {
        lv_obj_t *d = box(card, 0, 0, 1932, LV_SIZE_CONTENT, C_WELL, -1, 0, 22);
        lv_obj_set_style_pad_all(d, 36, 0);
        text(d, detail, F40, C_FG, 1860);
    }
    const char *log = jstr(m, "log");
    if (log)
        snprintf(a, sizeof a, T(S_ERR_HELP_LOG), log);
    else
        snprintf(a, sizeof a, "%s", T(S_ERR_HELP));
    text(card, a, F40, C_MUTED, 1932);
    box(card, 0, 0, 1, 32, -1, -1, 0, 0);
    lv_obj_t *row = stack(card, LV_FLEX_FLOW_ROW, 36);
    button(row, 460, 140, T(S_RETRY), 1, on_action, "back");
    button(row, 380, 140, T(S_POWEROFF), 0, on_action, "poweroff");
}

/* ---- dispatch ---- */

static void draw(const cJSON *m, int entering)
{
    const char *s = jstr(m, "screen");
    if (!s)
        return;
    if (!entering && !strcmp(s, "progress") && pg_steps) {
        update_progress(m);
        return;
    }
    lv_obj_clean(root);
    pg_steps = NULL;
    hold_fill = NULL;
    ta = proxy_ta = kb = NULL;
    username = pw_field = repeat_field = focused_field = NULL;
    frame();
    if (!strcmp(s, "welcome"))
        build_welcome(m);
    else if (!strcmp(s, "layouts"))
        build_layouts(m);
    else if (!strcmp(s, "account"))
        build_account(m);
    else if (!strcmp(s, "wifi"))
        build_wifi(m);
    else if (!strcmp(s, "confirm"))
        build_confirm(m);
    else if (!strcmp(s, "progress"))
        build_progress(m);
    else if (!strcmp(s, "done"))
        build_done(m);
    else if (!strcmp(s, "error"))
        build_error(m);
}

static void redraw_now(void *unused)
{
    (void)unused;
    if (cur)
        draw(cur, 1);
}

static void redraw(void)
{
    lv_async_call_cancel(redraw_now, NULL);
    lv_async_call(redraw_now, NULL);
}

void ui_show(cJSON *m)
{
    const char *s = jstr(m, "screen");
    if (!s) {
        cJSON_Delete(m);
        return;
    }
    int entering = strcmp(s, cur_screen) != 0;
    if (entering) {
        if (!strcmp(s, "layouts")) {
            snprintf(sel_layout, sizeof sel_layout, "%s", jstr(m, "selected") ? jstr(m, "selected") : "");
            snprintf(sel_region, sizeof sel_region, "%s", jstr(m, "region") ? jstr(m, "region") : "");
        } else if (!strcmp(s, "wifi")) {
            kb_mode = KB_LOWER;
            psk_shown = 0;
            typing_proxy = 0;
        } else if (!strcmp(s, "account")) {
            kb_mode = KB_LOWER;
            active_acc_idx = 0;
            acc_user[0] = acc_pw[0] = acc_rep[0] = 0;
            cJSON *al = cJSON_GetObjectItemCaseSensitive(m, "auto_login");
            auto_login = cJSON_IsBool(al) ? cJSON_IsTrue(al) : 1;
        } else if (!strcmp(s, "confirm")) {
            hold_fired = 0;
            hold_start = 0;
        }
    }
    if (!strcmp(s, "done")) {
        countdown = (int)jnum(m, "reboot_in", 0);
        lv_timer_reset(done_timer);
    }
    cJSON *old = cur;
    cur = m;
    snprintf(cur_screen, sizeof cur_screen, "%s", s);
    draw(m, entering);
    cJSON_Delete(old);
}

static int locate(lv_obj_t *o, const char *s, lv_point_t *pt)
{
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), s)) {
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        pt->x = (a.x1 + a.x2) / 2;
        pt->y = (a.y1 + a.y2) / 2;
        return 1;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        if (locate(lv_obj_get_child(o, (int32_t)i), s, pt))
            return 1;
    return 0;
}

int ui_locate(const char *s, lv_point_t *pt)
{
    lv_obj_update_layout(root);
    return locate(root, s, pt);
}

static unsigned char *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = n > 0 ? malloc((size_t)n) : NULL;
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) {
        free(d);
        d = NULL;
    }
    fclose(f);
    *size = (size_t)(n > 0 ? n : 0);
    return d;
}

int ui_init(lv_display_t *disp, const char *font_path, int english)
{
    char path[4096];
    lang = english ? 1 : 0;
    if (!font_path)
        font_path = getenv("PIANO_UI_FONT");
    if (!font_path) {
        ssize_t n = readlink("/proc/self/exe", path, sizeof path - 64);
        if (n > 0) {
            path[n] = 0;
            char *slash = strrchr(path, '/');
            strcpy(slash ? slash + 1 : path, "NotoSansCJKsc-Regular.otf");
            font_path = path;
        }
    }
    size_t size = 0;
    unsigned char *data = font_path ? read_file(font_path, &size) : NULL;
    if (!data) {
        fprintf(stderr, "cannot read font %s\n", font_path ? font_path : "(none)");
        return -1;
    }
    for (int i = 0; i < F_COUNT; i++)
        font[i] = lv_tiny_ttf_create_data_ex(data, size, FONT_PX[i], LV_FONT_KERNING_NORMAL, 256);

    root = lv_display_get_screen_active(disp);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_style_bg_color(root, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(root, font[F48], 0);
    lv_obj_set_style_text_color(root, lv_color_hex(C_FG), 0);
    lv_timer_create(hold_tick, 30, NULL);
    done_timer = lv_timer_create(done_tick, 1000, NULL);
    frame();
    return 0;
}
