// endy ツール（AviUtl2 汎用プラグイン）
//   ・オブジェクトの右クリック → endy → AI切り抜き：人物の形を作る
//       動画ファイルのオブジェクトから「endy マスク作成」を起動し、AI切り抜き_endy を付ける
//   ・オブジェクトの右クリック → endy → この曲のBPMを測る
//       音声/動画ファイルのオブジェクトの横に「BPM測定」を、曲のファイルを入れた状態で置く
#include <windows.h>
#include <shellapi.h>
#include <string>
#include <cstdlib>
#include <cwchar>
#include "plugin2.h"

static HOST_APP_TABLE* g_host = nullptr;

static std::wstring utf8_to_w(const char* s) {
    if (!s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

static std::wstring module_dir() {
    HMODULE hm = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)&module_dir, &hm);
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(hm, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    std::wstring p(buf, n);
    size_t k = p.find_last_of(L"\\/");
    return (k == std::wstring::npos) ? L"." : p.substr(0, k);
}

static void msg(const wchar_t* text) {
    MessageBoxW(GetActiveWindow(), text, L"endy", MB_OK | MB_ICONINFORMATION);
}

// 対象のオブジェクトのファイル名（動画 → 音声 の順に探す）
static std::string object_file(EDIT_SECTION* edit, OBJECT_HANDLE obj, bool allowAudio) {
    const wchar_t* effs[] = { L"動画ファイル", L"音声ファイル" };
    for (int i = 0; i < (allowAudio ? 2 : 1); i++) {
        if (edit->count_object_effect(obj, effs[i]) <= 0) continue;
        LPCSTR v = edit->get_object_item_value(obj, effs[i], L"ファイル");
        if (v && v[0]) return std::string(v);
    }
    return "";
}

static OBJECT_HANDLE target(EDIT_SECTION* edit) {
    OBJECT_HANDLE o = edit->get_focus_object();
    if (!o && edit->get_selected_object_num() > 0) o = edit->get_selected_object(0);
    return o;
}

// ---------------------------------------------------------------- BPM測定を置く
static const char* BPM_ALIAS = "[Object]\r\n[Object.0]\r\neffect.name=図形\r\n図形の種類=四角形\r\nサイズ=10\r\n縦横比=0.00\r\nライン幅=4000\r\n色=ffffff\r\n角を丸くする=0\r\n[Object.1]\r\neffect.name=標準描画\r\nX=0.00\r\nY=0.00\r\nZ=0.00\r\nGroup=1\r\n中心X=0.00\r\n中心Y=0.00\r\n中心Z=0.00\r\nGroup3=1\r\nX軸回転=0.00\r\nY軸回転=0.00\r\nZ軸回転=0.00\r\nGroup2=1\r\n拡大率=100.000\r\n縦横比=0.000\r\n透明度=0.00\r\n合成モード=通常\r\n[Object.2]\r\neffect.name=BPM測定_endy\r\n曲のファイル=@@FILE@@\r\n";

static void on_bpm(EDIT_SECTION* edit) {
    OBJECT_HANDLE obj = target(edit);
    if (!obj) { msg(L"曲のオブジェクトを選んでから、右クリックで選んでください。"); return; }
    std::string file = object_file(edit, obj, true);
    if (file.empty()) { msg(L"音声ファイル（または動画ファイル）のオブジェクトを右クリックして選んでください。"); return; }
    std::string alias(BPM_ALIAS);
    size_t k = alias.find("@@FILE@@");
    if (k != std::string::npos) alias.replace(k, 8, file);

    OBJECT_LAYER_FRAME lf = edit->get_object_layer_frame(obj);
    int len = lf.end - lf.start + 1;
    if (len < 1) len = 1;
    OBJECT_HANDLE created = nullptr;
    // 曲の上の空いているレイヤーに置く（なければ下）
    for (int d = 1; d < 100 && !created; d++) {
        int ly = lf.layer - d;
        if (ly >= 0) created = edit->create_object_from_alias(alias.c_str(), ly, lf.start, len);
        if (!created) created = edit->create_object_from_alias(alias.c_str(), lf.layer + d, lf.start, len);
    }
    if (!created) { msg(L"BPM測定を置ける空いたレイヤーが見つかりませんでした。"); return; }
    edit->set_focus_object(created);
    msg(L"曲の上に「BPM測定」を置きました。\n\n1. プレビューに BPM の候補が3つ出ます\n2. 曲を再生して、白い点が拍に合っている候補を「使う候補」で選ぶ\n3. その BPM と「最初の拍」の秒数を、タイムラインのグリッド（BPM）に入れる\n\n※「測定中」と出たら、曲を頭から再生してください。終わったら BPM測定 は消してOK");
}

EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host) {
    g_host = host;
    host->set_plugin_information(L"endy ツール v0.2 (BPM測定を右クリックから) by えんでぃー");
    host->register_object_menu(L"endy\\この曲のBPMを測る", on_bpm);
}
