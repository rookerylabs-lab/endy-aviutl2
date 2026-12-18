//----------------------------------------------------------------------------------
//  endy 音声エフェクト for AviUtl ExEdit2
//  1つのソースから EFFECT 番号ごとに別々の .auf2 を作る（1プラグイン=1エフェクトの仕様のため）
//    1 エコーアウト / 2 テープストップ / 3 巻き戻し / 4 スタッター
//    5 なめらかフェード / 6 ダッキング / 7 フィルタースイープ
//    8 イコライザー / 9 ラジオ・電話 / 10 ガサつき / 11 ASMR・耳元
//    12 DJつなぎ / 13 ビルドアップ / 14 ドロップの衝撃音 / 15 スクラッチ / 16 チューニング / 17 リバーブ
//
//  ※音声フィルタは「頭から順番に」少しずつ呼ばれる。過去の音を使う効果は
//    エフェクトごとの記憶（userdata）に入力を溜めておき、そこから読む。
//    途中に飛んだ時（シーク）は記憶をリセットする。
//----------------------------------------------------------------------------------
#include <windows.h>
#include <vector>
#include <cmath>
#include <algorithm>
#include <memory>
#include <cstdint>
#include "filter2.h"

#ifndef EFFECT
#define EFFECT 1
#endif

static const double PI = 3.14159265358979323846;

//---------------------------------------------------------------------
//  共通の部品
//---------------------------------------------------------------------
// 入力の記憶（リングバッファ）。添字はオブジェクト先頭からのサンプル番号
struct History {
	std::vector<float> L, R;
	int64_t start = 0, end = 0;   // 記憶している範囲 [start, end)
	int64_t N = 0;
	void init(int64_t n) { N = n; L.assign((size_t)n, 0.0f); R.assign((size_t)n, 0.0f); start = end = 0; }
	void reset(int64_t at) { start = end = at; }
	void push(const float* l, const float* r, int n, int64_t at) {
		if (at != end) reset(at);
		for (int i = 0; i < n; i++) {
			size_t k = (size_t)((at + i) % N);
			L[k] = l[i];
			R[k] = r[i];
		}
		end = at + n;
		if (end - start > N) start = end - N;
	}
	// 小数位置を線形補間で読む（記憶に無い所は0）
	void get(double pos, float& l, float& r) const {
		int64_t i0 = (int64_t)std::floor(pos);
		double f = pos - (double)i0;
		float l0 = 0, r0 = 0, l1 = 0, r1 = 0;
		if (i0 >= start && i0 < end) { size_t k = (size_t)(i0 % N); l0 = L[k]; r0 = R[k]; }
		if (i0 + 1 >= start && i0 + 1 < end) { size_t k = (size_t)((i0 + 1) % N); l1 = L[k]; r1 = R[k]; }
		l = (float)(l0 + (l1 - l0) * f);
		r = (float)(r0 + (r1 - r0) * f);
	}
};

// 2次のフィルタ（RBJ）
struct Biquad {
	double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
	double x1[2] = { 0, 0 }, x2[2] = { 0, 0 }, y1[2] = { 0, 0 }, y2[2] = { 0, 0 };
	void clear() { for (int c = 0; c < 2; c++) x1[c] = x2[c] = y1[c] = y2[c] = 0; }
	// 棚・山型（gainDb：上げ下げ）。type 3=低音の棚 4=高音の棚 5=山（ピーキング）
	void setEq(int type, double fc, double q, double gainDb, double sr) {
		fc = std::clamp(fc, 10.0, sr * 0.45);
		double A = std::pow(10.0, gainDb / 40.0);
		double w0 = 2 * PI * fc / sr, cs = std::cos(w0), sn = std::sin(w0);
		double al = sn / (2 * std::max(q, 0.1));
		double a0;
		if (type == 5) {
			b0 = 1 + al * A; b1 = -2 * cs; b2 = 1 - al * A;
			a0 = 1 + al / A; a1 = -2 * cs; a2 = 1 - al / A;
		} else {
			double sq = 2 * std::sqrt(A) * al;
			if (type == 3) {
				b0 = A * ((A + 1) - (A - 1) * cs + sq); b1 = 2 * A * ((A - 1) - (A + 1) * cs); b2 = A * ((A + 1) - (A - 1) * cs - sq);
				a0 = (A + 1) + (A - 1) * cs + sq; a1 = -2 * ((A - 1) + (A + 1) * cs); a2 = (A + 1) + (A - 1) * cs - sq;
			} else {
				b0 = A * ((A + 1) + (A - 1) * cs + sq); b1 = -2 * A * ((A - 1) + (A + 1) * cs); b2 = A * ((A + 1) + (A - 1) * cs - sq);
				a0 = (A + 1) - (A - 1) * cs + sq; a1 = 2 * ((A - 1) - (A + 1) * cs); a2 = (A + 1) - (A - 1) * cs - sq;
			}
		}
		b0 /= a0; b1 /= a0; b2 /= a0; a1 /= a0; a2 /= a0;
	}
	void set(int type, double fc, double q, double sr) {   // type 0=ローパス 1=ハイパス 2=バンドパス
		fc = std::clamp(fc, 10.0, sr * 0.45);
		double w0 = 2 * PI * fc / sr, cs = std::cos(w0), al = std::sin(w0) / (2 * std::max(q, 0.1));
		double a0;
		if (type == 0) { b0 = (1 - cs) / 2; b1 = 1 - cs; b2 = (1 - cs) / 2; }
		else if (type == 1) { b0 = (1 + cs) / 2; b1 = -(1 + cs); b2 = (1 + cs) / 2; }
		else { b0 = al; b1 = 0; b2 = -al; }
		a0 = 1 + al; a1 = -2 * cs; a2 = 1 - al;
		b0 /= a0; b1 /= a0; b2 /= a0; a1 /= a0; a2 /= a0;
	}
	float run(int c, float x) {
		double y = b0 * x + b1 * x1[c] + b2 * x2[c] - a1 * y1[c] - a2 * y2[c];
		x2[c] = x1[c]; x1[c] = x; y2[c] = y1[c]; y1[c] = y;
		if (!std::isfinite(y)) { clear(); y = 0; }
		return (float)y;
	}
};

static uint32_t rng(uint32_t& s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static float noise(uint32_t& s) { return (rng(s) & 0xffffff) / 8388608.0f - 1.0f; }

// エフェクト1つ分の記憶
struct State {
	History hist;
	int64_t next = -1;            // 次に来るはずのサンプル位置（飛んだかの判定）
	std::vector<float> dl, dr;    // エコーの遅延線
	int64_t dpos = 0;
	Biquad f1, f2, f3, f4, f5;
	double phase = 0, lastFc = -1, phase2 = 0;
	double hold[2] = { 0, 0 };     // サンプル間引き用
	int holdN = 0;
	// 残響（Freeverb 風：くし形8本＋オールパス4本、左右）
	std::vector<float> comb[2][8], ap[2][4];
	int cpos[2][8] = {}, apos[2][4] = {};
	float cst[2][8] = {};
	std::vector<float> haas;       // 左右の時間差（ぐるぐる用）
	int hpos = 0;
	double env = 0;
	uint32_t seed = 12345;
	bool inWin = false;
};

static void* func_create(int64_t) { return new State(); }
static void func_destroy(int64_t, void* p) { delete (State*)p; }

// 入出力（フィルタオブジェクトの時は下のレイヤー全体の音、それ以外はこのオブジェクトの音）
static bool isFilterObject(FILTER_PROC_AUDIO* a) { return (a->object->flag & OBJECT_INFO::FLAG_FILTER_OBJECT) != 0; }
static void readIO(FILTER_PROC_AUDIO* a, float* l, float* r) {
	if (isFilterObject(a)) { a->get_audiobuffer_data(l, 0); a->get_audiobuffer_data(r, 1); }
	else { a->get_sample_data(l, 0); a->get_sample_data(r, 1); }
}
static void writeIO(FILTER_PROC_AUDIO* a, const float* l, const float* r) {
	if (isFilterObject(a)) { a->set_audiobuffer_data(l, 0); a->set_audiobuffer_data(r, 1); }
	else { a->set_sample_data(l, 0); a->set_sample_data(r, 1); }
}

// 呼び出しの準備：飛んでいたら記憶をリセット
static State* prepare(FILTER_PROC_AUDIO* a, double histSec) {
	State* st = (State*)a->userdata;
	if (!st) return nullptr;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	int64_t need = (int64_t)(histSec * sr) + 4096;
	if (st->hist.N < need) st->hist.init(need);
	int64_t si = a->object->sample_index;
	if (st->next != si) {   // シークした
		st->hist.reset(si);
		st->f1.clear(); st->f2.clear(); st->f3.clear(); st->f4.clear(); st->f5.clear();
		for (int c = 0; c < 2; c++) {
			for (int k = 0; k < 8; k++) { std::fill(st->comb[c][k].begin(), st->comb[c][k].end(), 0.0f); st->cst[c][k] = 0; }
			for (int k = 0; k < 4; k++) std::fill(st->ap[c][k].begin(), st->ap[c][k].end(), 0.0f);
		}
		std::fill(st->haas.begin(), st->haas.end(), 0.0f);
		st->phase2 = 0; st->holdN = 0;
		std::fill(st->dl.begin(), st->dl.end(), 0.0f);
		std::fill(st->dr.begin(), st->dr.end(), 0.0f);
		st->env = 0; st->phase = 0; st->inWin = false;
	}
	st->next = si + a->object->sample_num;
	return st;
}

static double smooth01(double x) { x = std::clamp(x, 0.0, 1.0); return x * x * (3 - 2 * x); }
static double dbToGain(double db) { return std::pow(10.0, db / 20.0); }
static float softclip(float x) { return (float)std::tanh(x); }

// 残響を1サンプル進める（size 0〜1：部屋の大きさ、damp 0〜1：こもり）
static void reverbInit(State* st, int sr) {
	static const int CT[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
	static const int AT[4] = { 556, 441, 341, 225 };
	double k = sr / 44100.0;
	if (!st->comb[0][0].empty()) return;
	for (int c = 0; c < 2; c++) {
		for (int i = 0; i < 8; i++) st->comb[c][i].assign((size_t)((CT[i] + c * 23) * k) + 1, 0.0f);
		for (int i = 0; i < 4; i++) st->ap[c][i].assign((size_t)((AT[i] + c * 23) * k) + 1, 0.0f);
	}
}
static float reverbRun(State* st, int c, float x, double size, double damp) {
	float fb = (float)(0.70 + 0.28 * size), d = (float)(0.05 + 0.6 * damp);
	float out = 0;
	for (int i = 0; i < 8; i++) {
		auto& b = st->comb[c][i];
		int& p = st->cpos[c][i];
		float y = b[p];
		st->cst[c][i] = y * (1 - d) + st->cst[c][i] * d;
		b[p] = x + st->cst[c][i] * fb;
		if (++p >= (int)b.size()) p = 0;
		out += y;
	}
	out *= 0.125f;
	for (int i = 0; i < 4; i++) {
		auto& b = st->ap[c][i];
		int& p = st->apos[c][i];
		float bo = b[p];
		float y = -out + bo;
		b[p] = out + bo * 0.5f;
		if (++p >= (int)b.size()) p = 0;
		out = y;
	}
	return out;
}

//=====================================================================
#if EFFECT == 1   // エコーアウト
//=====================================================================
static FILTER_ITEM_TRACK t_len(L"残響にする長さ(秒)", 1.5, 0.05, 10.0, 0.01);
static FILTER_ITEM_TRACK t_time(L"間隔(ms)", 250, 20, 2000, 1);
static FILTER_ITEM_TRACK t_fb(L"減り方(%)", 55, 0, 95, 0.1);
static FILTER_ITEM_TRACK t_tone(L"こもり", 40, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_dry(L"元の音を残す(%)", 0, 0, 100, 0.1);
static FILTER_ITEM_CHECK c_pp(L"左右に跳ねる", true);
static void* items[] = { &t_len, &t_time, &t_fb, &t_tone, &t_dry, &c_pp, nullptr };
static const wchar_t* NAME = L"エコーアウト(endy)";
static const wchar_t* INFO = L"エコーアウト (endy) v0.1 ※オブジェクトの最後の数秒を、やまびこの残響に変えて自然に消す。残響の分だけオブジェクトを長めに伸ばして使う";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	size_t D = (size_t)(2.1 * sr);
	if (st->dl.size() != D) { st->dl.assign(D, 0); st->dr.assign(D, 0); st->dpos = 0; }
	int64_t total = a->object->sample_total, si = a->object->sample_index;
	int64_t win = total - (int64_t)(t_len.value * sr);
	size_t dly = (size_t)std::clamp(t_time.value / 1000.0 * sr, 1.0, (double)D - 1);
	float fb = (float)(t_fb.value / 100.0), dry = (float)(t_dry.value / 100.0);
	st->f1.set(0, 18000.0 * std::pow(800.0 / 18000.0, t_tone.value / 100.0), 0.7, sr);
	for (int i = 0; i < n; i++) {
		int64_t s = si + i;
		size_t rp = (size_t)((st->dpos + D - dly) % D);
		float yl = st->dl[rp], yr = st->dr[rp];
		double k = smooth01((double)(s - win) / (0.03 * sr));          // 窓に入って30msで切り替え
		float inL = (float)(l[i] * (1.0 - k)), inR = (float)(r[i] * (1.0 - k));
		float fl = st->f1.run(0, yl) * fb, fr = st->f1.run(1, yr) * fb;
		if (c_pp.value) { st->dl[st->dpos] = inL + fr; st->dr[st->dpos] = inR + fl; }
		else { st->dl[st->dpos] = inL + fl; st->dr[st->dpos] = inR + fr; }
		st->dpos = (st->dpos + 1) % D;
		l[i] = (float)(l[i] * (1.0 - k + k * dry) + yl * k);
		r[i] = (float)(r[i] * (1.0 - k + k * dry) + yr * k);
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 2   // テープストップ
//=====================================================================
static FILTER_ITEM_SELECT::ITEM pos_list[] = { { L"終わりで止まる", 0 }, { L"頭で動き出す", 1 }, { nullptr } };
static FILTER_ITEM_SELECT s_pos(L"場所", 0, pos_list);
static FILTER_ITEM_TRACK t_len(L"かかる時間(秒)", 0.8, 0.05, 5.0, 0.01);
static FILTER_ITEM_TRACK t_curve(L"カーブ", 2.0, 0.5, 5.0, 0.01);
static void* items[] = { &s_pos, &t_len, &t_curve, nullptr };
static const wchar_t* NAME = L"テープストップ(endy)";
static const wchar_t* INFO = L"テープストップ (endy) v0.1 ※ギュイーンと遅くなって止まる（または止まった所から動き出す）";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 6.0);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	st->hist.push(l.data(), r.data(), n, si);
	double Ls = t_len.value * sr, c = t_curve.value;
	for (int i = 0; i < n; i++) {
		int64_t s = si + i;
		double pos, rate;
		if (s_pos.value == 0) {
			double ws = (double)total - Ls;
			if (s < ws) continue;
			double u = std::clamp((s - ws) / Ls, 0.0, 1.0);
			rate = std::pow(1 - u, c);
			pos = ws + Ls * (1 - std::pow(1 - u, c + 1)) / (c + 1);      // 速さを積分した読み位置
		} else {
			double u = std::clamp(s / Ls, 0.0, 1.0);
			rate = std::pow(u, c);
			double lag = Ls - Ls / (c + 1);
			pos = (s < Ls) ? Ls * std::pow(u, c + 1) / (c + 1) : s - lag;
			if (s >= Ls) rate = 1;
		}
		float ol, orr;
		st->hist.get(pos, ol, orr);
		// 遅くなるほど高い音が落ちる
		double fc = 300 + 17000 * rate;
		if (std::fabs(fc - st->lastFc) > 50) { st->f1.set(0, fc, 0.7, sr); st->lastFc = fc; }
		l[i] = st->f1.run(0, ol);
		r[i] = st->f1.run(1, orr);
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 3   // 巻き戻し（VHS）
//=====================================================================
static FILTER_ITEM_TRACK t_len(L"巻き戻す長さ(秒)", 1.0, 0.1, 5.0, 0.01);
static FILTER_ITEM_TRACK t_spd(L"巻き戻す速さ(倍)", 4.0, 1.0, 12.0, 0.1);
static FILTER_ITEM_CHECK c_acc(L"だんだん速く", true);
static FILTER_ITEM_TRACK t_wob(L"ゆらぎ", 60, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_whine(L"キュルキュル音", 35, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_thin(L"細さ(ラジオっぽさ)", 50, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_noise(L"ノイズ", 20, 0, 100, 0.1);
static FILTER_ITEM_CHECK c_click(L"最後にガチャッ", true);
static FILTER_ITEM_TRACK t_gain(L"音量(%)", 100, 0, 200, 0.1);
static void* items[] = { &t_len, &t_spd, &c_acc, &t_wob, &t_whine, &t_thin, &t_noise, &c_click, &t_gain, nullptr };
static const wchar_t* NAME = L"巻き戻し(endy)";
static const wchar_t* INFO = L"巻き戻し (endy) v0.1 ※オブジェクトの最後の数秒で、今まで流れた音をVHSの巻き戻しのように逆再生する。直後に次のカットを置くと、いきなりその音から始まる";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 30.0);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	st->hist.push(l.data(), r.data(), n, si);
	double Ls = t_len.value * sr;
	double ws = (double)total - Ls;
	double k = t_spd.value, wob = t_wob.value / 100.0;
	double thin = t_thin.value / 100.0;
	double gain = t_gain.value / 100.0;
	const double wf = 7.0;   // ゆらぎの速さ(Hz)
	for (int i = 0; i < n; i++) {
		int64_t s = si + i;
		if (s < ws) continue;
		if (!st->inWin) {   // 窓に入った瞬間：フィルタとうなりを準備
			st->inWin = true;
			st->f1.set(1, 80 + thin * 900, 0.8, sr);
			st->f2.set(0, 18000 - thin * 14000, 0.8, sr);
			st->f1.clear(); st->f2.clear(); st->f3.clear(); st->f4.clear(); st->f5.clear();
		for (int c = 0; c < 2; c++) {
			for (int k = 0; k < 8; k++) { std::fill(st->comb[c][k].begin(), st->comb[c][k].end(), 0.0f); st->cst[c][k] = 0; }
			for (int k = 0; k < 4; k++) std::fill(st->ap[c][k].begin(), st->ap[c][k].end(), 0.0f);
		}
		std::fill(st->haas.begin(), st->haas.end(), 0.0f);
		st->phase2 = 0; st->holdN = 0; st->phase = 0;
			// 直前0.5秒の音の大きさに合わせて、うなりやノイズの大きさを決める
			double acc = 0; int cnt = 0;
			for (int64_t j = (int64_t)ws - sr / 2; j < (int64_t)ws; j += 4) {
				float a1, b1; st->hist.get((double)j, a1, b1);
				acc += a1 * a1 + b1 * b1; cnt += 2;
			}
			double rms = cnt ? std::sqrt(acc / cnt) : 0.1;
			st->env = std::clamp(rms * 4.0, 0.03, 1.0);
		}
		double tau = (s - ws) / sr;                 // 窓に入ってからの秒数
		double u = std::clamp((s - ws) / Ls, 0.0, 1.0);
		// 逆にさかのぼる量（速さを積分）
		double back = c_acc.value ? Ls * (u + (k - 1) * u * u * u / 3.0) : Ls * k * u;
		back += k * wob * 0.35 * (1 - std::cos(2 * PI * wf * tau)) / (2 * PI * wf) * sr;
		float ol, orr;
		st->hist.get(ws - back, ol, orr);
		double x = 0;
		ol = st->f2.run(0, st->f1.run(0, ol));
		orr = st->f2.run(1, st->f1.run(1, orr));
		// キュルキュル（上がっていくうなり＋ゆらぎ）
		double f = (1500 + 3000 * u) * (1 + 0.12 * wob * std::sin(2 * PI * 9 * tau));
		st->phase += 2 * PI * f / sr;
		if (st->phase > 2 * PI) st->phase -= 2 * PI;
		double am = 0.6 + 0.4 * std::sin(2 * PI * 5 * tau);
		x += (std::sin(st->phase) + 0.3 * std::sin(2 * st->phase)) * 0.06 * t_whine.value / 100.0 * am;
		x += noise(st->seed) * 0.05 * t_noise.value / 100.0;
		// 入りの「カチッ」と、最後の「ガチャッ」
		if (tau < 0.012) x += noise(st->seed) * 0.5 * (1 - tau / 0.012);
		double rest = (Ls - (s - ws)) / sr;
		if (c_click.value && rest < 0.06) {
			double e = rest / 0.06;
			x += (std::sin(2 * PI * 70 * (0.06 - rest)) * 0.6 + noise(st->seed) * 0.4) * e;
		}
		double fade = smooth01(tau / 0.015);
		x *= st->env;
		l[i] = (float)((ol * fade + x) * gain);
		r[i] = (float)((orr * fade + x) * gain);
	}
	if (si + n < ws) st->inWin = false;
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 4   // スタッター
//=====================================================================
static FILTER_ITEM_TRACK t_bpm(L"BPM", 120, 40, 300, 0.01);
static FILTER_ITEM_TRACK t_block(L"繰り返すまとまり(拍)", 1, 0.25, 8, 0.25);
static FILTER_ITEM_SELECT::ITEM div_list[] = { { L"4分", 1 }, { L"8分", 2 }, { L"16分", 4 }, { L"32分", 8 }, { nullptr } };
static FILTER_ITEM_SELECT s_div(L"細かさ", 4, div_list);
static FILTER_ITEM_TRACK t_gate(L"音の長さ(%)", 80, 5, 100, 0.1);
static FILTER_ITEM_CHECK c_up(L"だんだん高く", false);
static FILTER_ITEM_TRACK t_ofs(L"ずらし(秒)", 0, -2, 2, 0.001);
static void* items[] = { &t_bpm, &t_block, &s_div, &t_gate, &c_up, &t_ofs, nullptr };
static const wchar_t* NAME = L"スタッター(endy)";
static const wchar_t* INFO = L"スタッター (endy) v0.1 ※拍の頭の音を「ダダダダッ」と細かく繰り返す。オブジェクトの頭を拍に合わせて置く";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 10.0);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index;
	st->hist.push(l.data(), r.data(), n, si);
	double beat = 60.0 / t_bpm.value * sr;
	double B = beat * t_block.value;
	double S = beat / s_div.value;
	double ofs = t_ofs.value * sr;
	for (int i = 0; i < n; i++) {
		double s = (double)(si + i) - ofs;
		if (s < 0) continue;
		double blockStart = std::floor(s / B) * B;
		double inBlock = s - blockStart;
		int rep = (int)std::floor(inBlock / S);
		double within = inBlock - rep * S;
		if (rep == 0) continue;                   // 最初の1回はそのまま
		double rate = c_up.value ? std::pow(2.0, rep / 12.0) : 1.0;
		double src = blockStart + std::fmod(within * rate, S) + ofs;
		float ol, orr;
		st->hist.get(src, ol, orr);
		double g = S * t_gate.value / 100.0;
		double env = (within < g) ? std::min(1.0, (g - within) / (0.003 * sr)) * std::min(1.0, within / (0.001 * sr) + 0.2) : 0.0;
		l[i] = (float)(ol * env);
		r[i] = (float)(orr * env);
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 5   // なめらかフェード
//=====================================================================
static FILTER_ITEM_TRACK t_in(L"フェードイン(秒)", 0.5, 0, 20, 0.01);
static FILTER_ITEM_TRACK t_out(L"フェードアウト(秒)", 0.5, 0, 20, 0.01);
static FILTER_ITEM_SELECT::ITEM curve_list[] = { { L"等パワー(クロスフェード向き)", 0 }, { L"直線", 1 }, { L"ゆっくり", 2 }, { nullptr } };
static FILTER_ITEM_SELECT s_curve(L"カーブ", 0, curve_list);
static void* items[] = { &t_in, &t_out, &s_curve, nullptr };
static const wchar_t* NAME = L"なめらかフェード(endy)";
static const wchar_t* INFO = L"なめらかフェード (endy) v0.1 ※頭と終わりを自然にフェード。2つの音を重ねて両方に付けると、音量の落ち込みのないクロスフェードになる";

static double shape(double x) {
	x = std::clamp(x, 0.0, 1.0);
	if (s_curve.value == 0) return std::sin(x * PI / 2);
	if (s_curve.value == 1) return x;
	return smooth01(x);
}
static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	double fi = t_in.value * sr, fo = t_out.value * sr;
	for (int i = 0; i < n; i++) {
		double s = (double)(si + i);
		double g = 1.0;
		if (fi > 0) g *= shape(s / fi);
		if (fo > 0) g *= shape(((double)total - s) / fo);
		l[i] = (float)(l[i] * g);
		r[i] = (float)(r[i] * g);
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 6   // ダッキング
//=====================================================================
static FILTER_ITEM_TRACK t_depth(L"下げる量(%)", 70, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_th(L"反応する大きさ(dB)", -35, -70, 0, 0.1);
static FILTER_ITEM_TRACK t_att(L"下がる速さ(ms)", 20, 1, 500, 1);
static FILTER_ITEM_TRACK t_rel(L"戻る速さ(ms)", 400, 10, 3000, 1);
static void* items[] = { &t_depth, &t_th, &t_att, &t_rel, nullptr };
static const wchar_t* NAME = L"ダッキング(endy)";
static const wchar_t* INFO = L"ダッキング (endy) v0.1 ※BGMに付ける。BGMより上のレイヤーで声などが鳴っている間だけ、BGMを自動で下げる（実験的）";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st || isFilterObject(a)) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n), ml(n), mr(n);
	a->get_sample_data(l.data(), 0);
	a->get_sample_data(r.data(), 1);
	a->get_audiobuffer_data(ml.data(), 0);   // ここまでに重なった他のレイヤーの音
	a->get_audiobuffer_data(mr.data(), 1);
	double att = std::exp(-1.0 / (t_att.value / 1000.0 * sr));
	double rel = std::exp(-1.0 / (t_rel.value / 1000.0 * sr));
	double th = std::pow(10.0, t_th.value / 20.0);
	for (int i = 0; i < n; i++) {
		double lv = std::max(std::fabs(ml[i]), std::fabs(mr[i]));
		double co = lv > st->env ? att : rel;
		st->env = co * st->env + (1 - co) * lv;
		double k = smooth01((st->env - th) / (th * 2 + 1e-6));
		double g = 1.0 - t_depth.value / 100.0 * k;
		l[i] = (float)(l[i] * g);
		r[i] = (float)(r[i] * g);
	}
	a->set_sample_data(l.data(), 0);
	a->set_sample_data(r.data(), 1);
	return true;
}

//=====================================================================
#elif EFFECT == 7   // フィルタースイープ
//=====================================================================
static FILTER_ITEM_SELECT::ITEM type_list[] = { { L"こもる(ローパス)", 0 }, { L"細くなる(ハイパス)", 1 }, { L"ラジオ・電話", 2 }, { nullptr } };
static FILTER_ITEM_SELECT s_type(L"種類", 0, type_list);
static FILTER_ITEM_SELECT::ITEM mode_list[] = { { L"かかり具合で指定(中間点で動かせる)", 0 }, { L"頭から開いていく", 1 }, { L"終わりに向けてかかる", 2 }, { nullptr } };
static FILTER_ITEM_SELECT s_mode(L"動き", 1, mode_list);
static FILTER_ITEM_TRACK t_amt(L"かかり具合(%)", 100, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_len(L"動く時間(秒)", 2.0, 0.05, 30, 0.01);
static FILTER_ITEM_TRACK t_res(L"クセ(共鳴)", 30, 0, 100, 0.1);
static void* items[] = { &s_type, &s_mode, &t_amt, &t_len, &t_res, nullptr };
static const wchar_t* NAME = L"フィルタースイープ(endy)";
static const wchar_t* INFO = L"フィルタースイープ (endy) v0.1 ※音をこもらせたり細くしたりして、サビ前のタメや場面転換をつくる";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	double Ls = t_len.value * sr;
	double q = 0.707 + t_res.value / 100.0 * 6.0;
	const int BLK = 32;
	for (int i0 = 0; i0 < n; i0 += BLK) {
		double s = (double)(si + i0);
		double k = t_amt.value / 100.0;
		if (s_mode.value == 1) k *= 1.0 - smooth01(s / Ls);
		if (s_mode.value == 2) k *= smooth01((s - ((double)total - Ls)) / Ls);
		int type = s_type.value;
		if (type == 0) st->f1.set(0, 20000.0 * std::pow(150.0 / 20000.0, k), q, sr);
		else if (type == 1) st->f1.set(1, 20.0 * std::pow(5000.0 / 20.0, k), q, sr);
		else { st->f1.set(1, 20.0 * std::pow(500.0 / 20.0, k), q, sr); st->f2.set(0, 20000.0 * std::pow(3000.0 / 20000.0, k), q, sr); }
		int e = std::min(n, i0 + BLK);
		for (int i = i0; i < e; i++) {
			float xl = st->f1.run(0, l[i]), xr = st->f1.run(1, r[i]);
			if (type == 2) { xl = st->f2.run(0, xl); xr = st->f2.run(1, xr); }
			l[i] = xl; r[i] = xr;
		}
	}
	writeIO(a, l.data(), r.data());
	return true;
}
//=====================================================================
#elif EFFECT == 8   // イコライザー
//=====================================================================
static FILTER_ITEM_SELECT::ITEM pre_list[] = {
	{ L"手動", 0 }, { L"低音を強く", 1 }, { L"ドンシャリ", 2 }, { L"声をはっきり", 3 },
	{ L"こもらせる", 4 }, { L"シャリシャリ（ガサつき）", 5 }, { L"低音を消す", 6 }, { nullptr } };
static FILTER_ITEM_SELECT s_pre(L"おまかせ", 0, pre_list);
static FILTER_ITEM_TRACK t_lo(L"低音(dB)", 0, -24, 24, 0.1);
static FILTER_ITEM_TRACK t_mid(L"中音(dB)", 0, -24, 24, 0.1);
static FILTER_ITEM_TRACK t_hi(L"高音(dB)", 0, -24, 24, 0.1);
static FILTER_ITEM_TRACK t_midf(L"中音の高さ(Hz)", 1000, 200, 5000, 1);
static FILTER_ITEM_TRACK t_gain(L"全体の音量(dB)", 0, -24, 12, 0.1);
static void* items[] = { &s_pre, &t_lo, &t_mid, &t_hi, &t_midf, &t_gain, nullptr };
static const wchar_t* NAME = L"イコライザー(endy)";
static const wchar_t* INFO = L"イコライザー (endy) v0.1 ※低音・中音・高音を上げ下げする。「おまかせ」で定番の音にしてから、3つのつまみで微調整できる";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	static const double P[7][3] = { {0,0,0}, {7,0,0}, {6,-3,5}, {-3,4,2}, {2,-2,-14}, {-6,-2,9}, {-24,0,0} };
	int pi = std::clamp(s_pre.value, 0, 6);
	double lo = t_lo.value + P[pi][0], mid = t_mid.value + P[pi][1], hi = t_hi.value + P[pi][2];
	st->f1.setEq(3, 120, 0.7, lo, sr);
	st->f2.setEq(5, t_midf.value, 0.8, mid, sr);
	st->f3.setEq(4, 6000, 0.7, hi, sr);
	float g = (float)dbToGain(t_gain.value);
	for (int i = 0; i < n; i++) {
		for (int c = 0; c < 2; c++) {
			float& x = c ? r[i] : l[i];
			float y = st->f3.run(c, st->f2.run(c, st->f1.run(c, x))) * g;
			x = y;
		}
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 9   // ラジオ・電話
//=====================================================================
static FILTER_ITEM_SELECT::ITEM kind_list[] = {
	{ L"ラジオ", 0 }, { L"電話", 1 }, { L"トランシーバー", 2 }, { L"古いレコード", 3 }, { L"拡声器", 4 }, { L"壁の向こう", 5 }, { nullptr } };
static FILTER_ITEM_SELECT s_kind(L"種類", 0, kind_list);
static FILTER_ITEM_TRACK t_amt(L"強さ(%)", 100, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_noise(L"ノイズ", 30, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_drive(L"ひずみ", 40, 0, 100, 0.1);
static void* items[] = { &s_kind, &t_amt, &t_noise, &t_drive, nullptr };
static const wchar_t* NAME = L"ラジオ・電話(endy)";
static const wchar_t* INFO = L"ラジオ・電話 (endy) v0.1 ※ラジオ・電話・トランシーバー・古いレコード・拡声器・壁の向こうから聞こえるような音にする";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	//                        下(Hz) 上(Hz)  ひずみ倍  ノイズの種類(0=サー 1=パチパチ 2=ガサガサ)
	static const double K[6][4] = { {300, 4500, 1.0, 0}, {350, 3200, 1.3, 2}, {500, 2800, 2.5, 0}, {120, 5000, 0.6, 1}, {600, 4000, 3.0, 2}, {20, 500, 0.2, 0} };
	int k = std::clamp(s_kind.value, 0, 5);
	st->f1.set(1, K[k][0], 0.9, sr);
	st->f2.set(0, K[k][1], 0.9, sr);
	st->f3.set(1, K[k][0], 0.9, sr);
	st->f4.set(0, K[k][1], 0.9, sr);
	double amt = t_amt.value / 100.0;
	double drive = 1.0 + t_drive.value / 100.0 * 6.0 * K[k][2];
	double nz = t_noise.value / 100.0;
	for (int i = 0; i < n; i++) {
		float mono = (l[i] + r[i]) * 0.5f;
		float y = st->f2.run(0, st->f1.run(0, mono));
		y = (float)(std::tanh(y * drive) / drive * 1.6);   // 小さい音は元の大きさのまま、大きい音だけひずむ
		y = st->f4.run(0, st->f3.run(0, y));
		// ノイズ
		float nn = 0;
		if (K[k][3] == 0) nn = noise(st->seed) * 0.02f;
		else if (K[k][3] == 1) { nn = noise(st->seed) * 0.006f; if ((rng(st->seed) & 4095) < 3) nn += noise(st->seed) * 0.35f; }
		else nn = noise(st->seed) * 0.03f * (float)(0.6 + 0.4 * std::sin(st->phase += 2 * PI * 3.0 / sr));
		y += (float)(nn * nz * 2.0);
		l[i] = (float)(l[i] * (1 - amt) + y * amt);
		r[i] = (float)(r[i] * (1 - amt) + y * amt);
	}
	if (st->phase > 2 * PI) st->phase = std::fmod(st->phase, 2 * PI);
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 10   // ガサつき（Lo-Fi）
//=====================================================================
static FILTER_ITEM_TRACK t_bits(L"ビット数", 8, 2, 16, 1);
static FILTER_ITEM_TRACK t_down(L"音の粗さ(間引き)", 4, 1, 40, 1);
static FILTER_ITEM_TRACK t_drive(L"ひずみ", 20, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_tone(L"こもり", 30, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_mix(L"かかり具合(%)", 100, 0, 100, 0.1);
static void* items[] = { &t_bits, &t_down, &t_drive, &t_tone, &t_mix, nullptr };
static const wchar_t* NAME = L"ガサつき(endy)";
static const wchar_t* INFO = L"ガサつき (endy) v0.1 ※ファミコンや古いゲーム機、壊れかけのスピーカーのような、ザラついた音にする";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	double q = std::pow(2.0, t_bits.value - 1);
	int down = std::max(1, (int)t_down.value);
	double drive = 1.0 + t_drive.value / 100.0 * 8.0;
	double mix = t_mix.value / 100.0;
	st->f1.set(0, 18000.0 * std::pow(1500.0 / 18000.0, t_tone.value / 100.0), 0.7, sr);
	for (int i = 0; i < n; i++) {
		if (st->holdN <= 0) {
			st->hold[0] = l[i]; st->hold[1] = r[i]; st->holdN = down;
		}
		st->holdN--;
		for (int c = 0; c < 2; c++) {
			float& x = c ? r[i] : l[i];
			double v = std::tanh(st->hold[c] * drive) / drive;
			v = std::round(v * q) / q;
			float y = st->f1.run(c, (float)v);
			x = (float)(x * (1 - mix) + y * mix);
		}
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 11   // ASMR・耳元
//=====================================================================
static FILTER_ITEM_SELECT::ITEM mode_list[] = {
	{ L"耳元（近い）", 0 }, { L"ささやき", 1 }, { L"ぐるぐる回る（8D）", 2 }, { L"片耳に寄る", 3 }, { nullptr } };
static FILTER_ITEM_SELECT s_mode(L"種類", 0, mode_list);
static FILTER_ITEM_TRACK t_amt(L"強さ(%)", 70, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_spd(L"回る速さ(周/秒)", 0.15, 0.02, 2.0, 0.01);
static FILTER_ITEM_TRACK t_side(L"寄る向き(左-右+)", 70, -100, 100, 0.1);
static void* items[] = { &s_mode, &t_amt, &t_spd, &t_side, nullptr };
static const wchar_t* NAME = L"ASMR・耳元(endy)";
static const wchar_t* INFO = L"ASMR・耳元 (endy) v0.1 ※耳元で聞こえるような近い音、ささやき、頭の周りをぐるぐる回る音（イヤホン推奨）";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	double amt = t_amt.value / 100.0;
	int m = s_mode.value;
	size_t H = (size_t)(0.0012 * sr) + 2;     // 耳の間の時間差（約0.7ms）
	if (st->haas.size() != H * 2) { st->haas.assign(H * 2, 0.0f); st->hpos = 0; }
	if (m == 0) {        // 近接効果：低音と息づかい（4k・12k）を足し、左右を少し狭める
		st->f1.setEq(3, 180, 0.7, 6 * amt, sr);
		st->f2.setEq(5, 4000, 1.0, 3 * amt, sr);
		st->f3.setEq(4, 11000, 0.7, 4 * amt, sr);
	} else if (m == 1) { // ささやき：低音を切り、空気感を強く
		st->f1.set(1, 120 + 300 * amt, 0.7, sr);
		st->f2.setEq(5, 3000, 0.9, 3 * amt, sr);
		st->f3.setEq(4, 9000, 0.7, 8 * amt, sr);
	}
	for (int i = 0; i < n; i++) {
		float xl = l[i], xr = r[i];
		if (m <= 1) {
			float yl = st->f3.run(0, st->f2.run(0, st->f1.run(0, xl)));
			float yr = st->f3.run(1, st->f2.run(1, st->f1.run(1, xr)));
			float comp = (float)dbToGain(-3.0 * amt);
			yl *= comp; yr *= comp;
			float mid = (yl + yr) * 0.5f, side = (yl - yr) * 0.5f * (float)(1 - 0.5 * amt);
			l[i] = mid + side; r[i] = mid - side;
		} else {
			// 位置（角度）：回る or 片側
			double ang;
			if (m == 2) { st->phase += 2 * PI * t_spd.value / sr; ang = st->phase; }
			else ang = t_side.value / 100.0 * PI / 2;
			double pan = std::sin(ang);                   // -1=左 +1=右
			double front = std::cos(ang);                 // 後ろに回ると少しこもる
			float mono = (xl + xr) * 0.5f;
			// 遠い側の耳は、少し遅れて小さく、こもって聞こえる
			size_t wp = (size_t)st->hpos;
			st->haas[wp] = mono;
			double dly = std::fabs(pan) * (H - 1);
			double rp = (double)wp - dly;
			while (rp < 0) rp += (double)st->haas.size();
			size_t i0 = (size_t)rp % st->haas.size(), i1 = (i0 + 1) % st->haas.size();
			double fr = rp - std::floor(rp);
			float late = (float)(st->haas[i0] * (1 - fr) + st->haas[i1] * fr);
			st->hpos = (int)((wp + 1) % st->haas.size());
			double fc = 3000 + 15000 * (1 - std::fabs(pan) * 0.8) * (0.7 + 0.3 * std::max(front, 0.0));
			if (std::fabs(fc - st->lastFc) > 200) { st->f4.set(0, fc, 0.7, sr); st->lastFc = fc; }
			float farS = st->f4.run(0, late) * (float)(1 - 0.75 * std::fabs(pan));
			float nearS = mono * (float)(0.85 + 0.15 * std::fabs(pan));
			float pl = pan < 0 ? nearS : farS, pr = pan < 0 ? farS : nearS;
			l[i] = (float)(xl * (1 - amt) + pl * amt);
			r[i] = (float)(xr * (1 - amt) + pr * amt);
		}
	}
	if (st->phase > 2 * PI) st->phase = std::fmod(st->phase, 2 * PI);
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 12   // DJつなぎ
//=====================================================================
static FILTER_ITEM_SELECT::ITEM side_list[] = { { L"出ていく曲（終わりに付ける）", 0 }, { L"入ってくる曲（頭に付ける）", 1 }, { nullptr } };
static FILTER_ITEM_SELECT s_side(L"この曲は", 0, side_list);
static FILTER_ITEM_TRACK t_len(L"つなぐ長さ(秒)", 4.0, 0.2, 30.0, 0.01);
static FILTER_ITEM_CHECK c_bass(L"低音を入れ替える", true);
static FILTER_ITEM_CHECK c_vol(L"音量も入れ替える", true);
static void* items[] = { &s_side, &t_len, &c_bass, &c_vol, nullptr };
static const wchar_t* NAME = L"DJつなぎ(endy)";
static const wchar_t* INFO = L"DJつなぎ (endy) v0.1 ※2曲を重ねて、出ていく曲と入ってくる曲の両方に付ける。低音をぶつけずに、DJのようになめらかに入れ替わる";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	double Ls = t_len.value * sr;
	const int BLK = 32;
	for (int i0 = 0; i0 < n; i0 += BLK) {
		double s = (double)(si + i0);
		double u = (s_side.value == 0) ? (s - ((double)total - Ls)) / Ls : s / Ls;   // 0→1
		u = std::clamp(u, 0.0, 1.0);
		double vol = 1.0, cut;
		if (s_side.value == 0) {
			// 出ていく：前半で低音を抜き（相手に渡す）、後半で音量を下げる
			cut = c_bass.value ? 20.0 * std::pow(300.0 / 20.0, smooth01(u * 2.0)) : 20.0;
			if (c_vol.value) vol = std::cos(smooth01(u) * PI / 2);
		} else {
			// 入ってくる：最初は低音なしで入り、真ん中で低音を受け取る
			cut = c_bass.value ? 20.0 * std::pow(300.0 / 20.0, 1.0 - smooth01(u * 2.0 - 1.0)) : 20.0;
			if (c_vol.value) vol = std::sin(smooth01(u) * PI / 2);
		}
		if (u <= 0.0 && s_side.value == 0) cut = 20.0;
		st->f1.set(1, cut, 0.7, sr);
		int e = std::min(n, i0 + BLK);
		for (int i = i0; i < e; i++) {
			float yl = (cut > 21.0) ? st->f1.run(0, l[i]) : l[i];
			float yr = (cut > 21.0) ? st->f1.run(1, r[i]) : r[i];
			if (cut <= 21.0) { st->f1.run(0, l[i]); st->f1.run(1, r[i]); }
			l[i] = (float)(yl * vol); r[i] = (float)(yr * vol);
		}
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 13   // ビルドアップ
//=====================================================================
static FILTER_ITEM_TRACK t_len(L"盛り上げる長さ(秒)", 4.0, 0.5, 30.0, 0.01);
static FILTER_ITEM_TRACK t_bpm(L"BPM", 128, 40, 300, 0.01);
static FILTER_ITEM_TRACK t_gate(L"刻み", 70, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_sweep(L"細くする", 70, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_riser(L"シューッという音", 50, 0, 100, 0.1);
static FILTER_ITEM_CHECK c_cut(L"最後に一瞬止める", true);
static void* items[] = { &t_len, &t_bpm, &t_gate, &t_sweep, &t_riser, &c_cut, nullptr };
static const wchar_t* NAME = L"ビルドアップ(endy)";
static const wchar_t* INFO = L"ビルドアップ (endy) v0.1 ※曲の終わり（サビ・ドロップの直前）を、刻みがどんどん速くなり、音が細く上がっていく「溜め」にする。BPMは曲に合わせる";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	double Ls = t_len.value * sr, ws = (double)total - Ls;
	double beat = 60.0 / std::max(t_bpm.value, 1.0) * sr;
	const int BLK = 32;
	for (int i0 = 0; i0 < n; i0 += BLK) {
		double s = (double)(si + i0);
		double u = std::clamp((s - ws) / Ls, 0.0, 1.0);
		if (u > 0) {
			st->f1.set(1, 20.0 * std::pow(2500.0 / 20.0, std::pow(u, 1.5) * t_sweep.value / 100.0), 1.2, sr);
			st->f2.set(2, 300.0 * std::pow(9000.0 / 300.0, u), 2.0, sr);   // シューッのバンド
		}
		int e = std::min(n, i0 + BLK);
		for (int i = i0; i < e; i++) {
			double ss = (double)(si + i);
			double uu = std::clamp((ss - ws) / Ls, 0.0, 1.0);
			if (uu <= 0) { st->f1.run(0, l[i]); st->f1.run(1, r[i]); continue; }
			// 刻み：1拍→1/2→1/4→1/8→1/16 とだんだん細かく
			int lv = std::min(4, (int)(uu * 5.0));
			double div = beat / std::pow(2.0, lv);
			double ph = std::fmod(ss - ws, div) / div;
			double gate = 1.0 - t_gate.value / 100.0 * smooth01(uu * 1.5) * (ph < 0.55 ? 0.0 : 1.0);
			double vol = 1.0 + 0.4 * uu;
			float rz = st->f2.run(0, noise(st->seed)) * (float)(uu * uu * t_riser.value / 100.0 * 0.5);
			float yl = st->f1.run(0, l[i]), yr = st->f1.run(1, r[i]);
			float ol = (float)(yl * gate * vol) + rz, orr = (float)(yr * gate * vol) + rz;
			if (c_cut.value && ss > total - 0.12 * sr) { ol = 0; orr = 0; }   // ドロップ前の一瞬の無音
			l[i] = softclip(ol); r[i] = softclip(orr);
		}
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 14   // ドロップの衝撃音
//=====================================================================
static FILTER_ITEM_TRACK t_amt(L"強さ(%)", 80, 0, 200, 0.1);
static FILTER_ITEM_TRACK t_len(L"長さ(秒)", 1.2, 0.1, 5.0, 0.01);
static FILTER_ITEM_TRACK t_low(L"低さ(Hz)", 50, 25, 120, 0.1);
static FILTER_ITEM_TRACK t_hit(L"アタックの強さ", 60, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_rev(L"響き", 40, 0, 100, 0.1);
static void* items[] = { &t_amt, &t_len, &t_low, &t_hit, &t_rev, nullptr };
static const wchar_t* NAME = L"ドロップの衝撃音(endy)";
static const wchar_t* INFO = L"ドロップの衝撃音 (endy) v0.1 ※オブジェクトの頭に「ドゥーン」という重い衝撃音を足す。サビやドロップの入り、場面の切り替わりに";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	reverbInit(st, sr);
	int64_t si = a->object->sample_index;
	double Ls = t_len.value * sr, amt = t_amt.value / 100.0;
	if (si == 0) st->phase = 0;
	st->f1.set(0, 900, 0.7, sr);
	for (int i = 0; i < n; i++) {
		double s = (double)(si + i);
		float add = 0;
		if (s < Ls * 1.5) {
			double t = s / sr;
			double u = s / Ls;
			// 低い「ドゥーン」：高い所から一気に下がるサイン波
			double f = t_low.value * (1.0 + 2.5 * std::exp(-t * 25.0));
			st->phase += 2 * PI * f / sr;
			double env = std::exp(-u * 3.5) * smooth01(s / (0.004 * sr));
			add += (float)(std::sin(st->phase) * env * 0.9);
			// アタック：最初の一瞬のノイズ
			double hitEnv = std::exp(-t * 30.0) * t_hit.value / 100.0;
			add += st->f1.run(0, noise(st->seed)) * (float)(hitEnv * 1.2);
		}
		float wl = add, wr = add;
		if (t_rev.value > 0) {
			float rl = reverbRun(st, 0, add * 0.4f, 0.8, 0.4), rr = reverbRun(st, 1, add * 0.4f, 0.8, 0.4);
			wl += rl * (float)(t_rev.value / 100.0 * 1.5); wr += rr * (float)(t_rev.value / 100.0 * 1.5);
		}
		l[i] = softclip(l[i] + (float)(wl * amt));
		r[i] = softclip(r[i] + (float)(wr * amt));
	}
	if (st->phase > 2 * PI * 1000) st->phase = std::fmod(st->phase, 2 * PI);
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 15   // スクラッチ
//=====================================================================
static FILTER_ITEM_SELECT::ITEM pos_list[] = { { L"終わりでスクラッチ", 0 }, { L"頭でスクラッチ", 1 }, { nullptr } };
static FILTER_ITEM_SELECT s_pos(L"場所", 0, pos_list);
static FILTER_ITEM_TRACK t_len(L"長さ(秒)", 1.0, 0.1, 5.0, 0.01);
static FILTER_ITEM_TRACK t_cnt(L"こする回数", 4, 1, 16, 1);
static FILTER_ITEM_TRACK t_depth(L"こする幅(秒)", 0.12, 0.02, 0.6, 0.01);
static void* items[] = { &s_pos, &t_len, &t_cnt, &t_depth, nullptr };
static const wchar_t* NAME = L"スクラッチ(endy)";
static const wchar_t* INFO = L"スクラッチ (endy) v0.1 ※レコードを手でこすったような「キュキュッ」という音にする。曲の終わりや頭のつなぎに";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 6.0);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	st->hist.push(l.data(), r.data(), n, si);
	double Ls = t_len.value * sr;
	double ws = (s_pos.value == 0) ? (double)total - Ls : 0.0;
	double D = t_depth.value * sr, cnt = std::max(1.0, t_cnt.value);
	for (int i = 0; i < n; i++) {
		double s = (double)(si + i);
		double u = (s - ws) / Ls;
		if (u < 0 || u >= 1) continue;
		// こする：前後に往復（三角に近い動き）。押す時は速く、戻す時も速い
		double ph = u * cnt;
		double tri = std::fabs(std::fmod(ph, 1.0) * 2.0 - 1.0);     // 1→0→1
		double off = -D * (1.0 - tri);
		double base = (s_pos.value == 0) ? ws : Ls;                   // 頭の時は少し先の音を使う
		double pos = (s_pos.value == 0) ? base + off : std::min(s, base + off);
		float ol, orr;
		st->hist.get(std::max(pos, (double)st->hist.start), ol, orr);
		double spd = std::fabs(2.0 * D * cnt / Ls);                   // こする速さ（音の高さ）
		double fc = std::clamp(600.0 * spd + 300.0, 300.0, 16000.0);
		if (std::fabs(fc - st->lastFc) > 100) { st->f1.set(0, fc, 0.8, sr); st->lastFc = fc; }
		double edge = smooth01(std::min(u, 1.0 - u) / 0.03);
		l[i] = (float)(l[i] * (1 - edge) + st->f1.run(0, ol) * edge * 1.2);
		r[i] = (float)(r[i] * (1 - edge) + st->f1.run(1, orr) * edge * 1.2);
	}
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 16   // チューニング（ラジオの選局）
//=====================================================================
static FILTER_ITEM_SELECT::ITEM pos_list[] = { { L"終わり：ザザッと消える", 0 }, { L"頭：ザザッから現れる", 1 }, { nullptr } };
static FILTER_ITEM_SELECT s_pos(L"場所", 0, pos_list);
static FILTER_ITEM_TRACK t_len(L"長さ(秒)", 1.2, 0.1, 6.0, 0.01);
static FILTER_ITEM_TRACK t_noise(L"ザザッの強さ", 60, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_whis(L"ピューという音", 40, 0, 100, 0.1);
static void* items[] = { &s_pos, &t_len, &t_noise, &t_whis, nullptr };
static const wchar_t* NAME = L"チューニング(endy)";
static const wchar_t* INFO = L"チューニング (endy) v0.1 ※ラジオの局を変えるような「ザザッ…ピュー」で曲を切り替える。終わりに付けて消える／頭に付けて現れる";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	double Ls = t_len.value * sr;
	const int BLK = 32;
	for (int i0 = 0; i0 < n; i0 += BLK) {
		double s = (double)(si + i0);
		double u = (s_pos.value == 0) ? (s - ((double)total - Ls)) / Ls : 1.0 - s / Ls;   // 0=普通 1=局から外れた
		u = std::clamp(u, 0.0, 1.0);
		double k = smooth01(u);
		if (k > 0) {
			double c = 1200.0 * std::pow(2.0, std::sin(u * 9.0) * 1.2);
			st->f1.set(2, c, 1.0 + 4.0 * k, sr);
		}
		int e = std::min(n, i0 + BLK);
		for (int i = i0; i < e; i++) {
			if (k <= 0) { st->f1.run(0, l[i]); st->f1.run(1, r[i]); continue; }
			float nz = noise(st->seed) * (float)(t_noise.value / 100.0 * 0.25 * k);
			if ((rng(st->seed) & 2047) < 6) nz += noise(st->seed) * (float)(0.4 * k);   // バチッ
			double wf = 600 + 2600 * (0.5 + 0.5 * std::sin(u * 13.0));
			st->phase += 2 * PI * wf / sr;
			float wh = (float)(std::sin(st->phase) * t_whis.value / 100.0 * 0.12 * std::sin(PI * u));
			float bl = st->f1.run(0, l[i]), br = st->f1.run(1, r[i]);
			double dry = 1.0 - k;
			l[i] = (float)(l[i] * dry + bl * k * 0.8) + nz + wh;
			r[i] = (float)(r[i] * dry + br * k * 0.8) + nz + wh;
			if (u >= 0.999) { l[i] = nz; r[i] = nz; }
		}
	}
	if (st->phase > 2 * PI * 1000) st->phase = std::fmod(st->phase, 2 * PI);
	writeIO(a, l.data(), r.data());
	return true;
}

//=====================================================================
#elif EFFECT == 17   // リバーブ・残響で消える
//=====================================================================
static FILTER_ITEM_SELECT::ITEM mode_list[] = { { L"終わりで残響に溶ける", 0 }, { L"ずっと響かせる", 1 }, { nullptr } };
static FILTER_ITEM_SELECT s_mode(L"使い方", 0, mode_list);
static FILTER_ITEM_TRACK t_len(L"溶ける長さ(秒)", 1.5, 0.1, 10.0, 0.01);
static FILTER_ITEM_TRACK t_size(L"部屋の広さ", 80, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_damp(L"こもり", 40, 0, 100, 0.1);
static FILTER_ITEM_TRACK t_wet(L"響きの量(%)", 35, 0, 100, 0.1);
static void* items[] = { &s_mode, &t_len, &t_size, &t_damp, &t_wet, nullptr };
static const wchar_t* NAME = L"リバーブ(endy)";
static const wchar_t* INFO = L"リバーブ (endy) v0.1 ※ホールや広い部屋の響き。「終わりで残響に溶ける」は、最後の数秒を響きだけにしてフワッと消す（オブジェクトを残響の分だけ長めに）";

static bool func_proc_audio(FILTER_PROC_AUDIO* a) {
	State* st = prepare(a, 0.1);
	if (!st) return true;
	int n = a->object->sample_num;
	int sr = a->scene->sample_rate > 0 ? a->scene->sample_rate : 44100;
	std::vector<float> l(n), r(n);
	readIO(a, l.data(), r.data());
	reverbInit(st, sr);
	int64_t si = a->object->sample_index, total = a->object->sample_total;
	double Ls = t_len.value * sr, ws = (double)total - Ls;
	double size = t_size.value / 100.0, damp = t_damp.value / 100.0, wet = t_wet.value / 100.0;
	for (int i = 0; i < n; i++) {
		double s = (double)(si + i);
		double k = (s_mode.value == 0) ? smooth01((s - ws) / (0.25 * Ls)) : 0.0;     // 溶け始め
		double cutIn = (s_mode.value == 0) ? 1.0 - smooth01((s - ws) / (0.15 * Ls)) : 1.0;   // 新しい音を入れるのをやめる
		float inL = (float)(l[i] * cutIn), inR = (float)(r[i] * cutIn);
		float yl = reverbRun(st, 0, inL * 0.5f, size, damp);
		float yr = reverbRun(st, 1, inR * 0.5f, size, damp);
		double w = (s_mode.value == 0) ? wet + (1.0 - wet) * k : wet;
		double dry = (1.0 - k) * (1.0 - 0.4 * wet);
		l[i] = (float)(l[i] * dry + yl * w * 1.2);
		r[i] = (float)(r[i] * dry + yr * w * 1.2);
	}
	writeIO(a, l.data(), r.data());
	return true;
}

#endif

//---------------------------------------------------------------------
//  プラグイン登録
//---------------------------------------------------------------------
static FILTER_PLUGIN_TABLE filter_plugin_table = {
#if EFFECT == 6
	FILTER_PLUGIN_TABLE::FLAG_AUDIO | FILTER_PLUGIN_TABLE::FLAG_USERDATA,
#else
	FILTER_PLUGIN_TABLE::FLAG_AUDIO | FILTER_PLUGIN_TABLE::FLAG_FILTER | FILTER_PLUGIN_TABLE::FLAG_USERDATA,
#endif
	NAME,
	L"endy\\音声",
	INFO,
	items,
	nullptr,
	func_proc_audio,
	func_create,
	func_destroy,
};

EXTERN_C __declspec(dllexport) bool InitializePlugin(DWORD) { return true; }
EXTERN_C __declspec(dllexport) void UninitializePlugin() {}
EXTERN_C __declspec(dllexport) FILTER_PLUGIN_TABLE* GetFilterPluginTable(void) { return &filter_plugin_table; }
