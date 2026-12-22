// sceSasCore: the PSP's software audio mixer (VAG ADPCM voices, pitch,
// volume and ADSR envelopes). Semantics follow PPSSPP's Core/HW/SasAudio.*
// and Core/HLE/sceSas.cpp (GPL-2.0+), adapted to this runtime's flat guest
// memory and immediate mixing.
#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "kernel.h"

namespace {

constexpr int VOICES = 32;
constexpr int VOL_MAX = 0x1000;
constexpr int MAX_GRAIN = 2048;
constexpr int PITCH_MIN = 0x0000;
constexpr int PITCH_BASE = 0x1000;
constexpr int PITCH_MASK = 0x0FFF;
constexpr int PITCH_SHIFT = 12;
constexpr int PITCH_MAX = 0x4000;
constexpr int ENV_HEIGHT_MAX = 0x40000000;
constexpr int ENV_FREQ_MAX = 0x7FFFFFFF;

// Public PSP error codes (PPSSPP Core/HLE/ErrorCodes.h).
enum : u32 {
	SAS_INVALID_GRAIN = 0x80420001,
	SAS_INVALID_MAX_VOICES = 0x80420002,
	SAS_INVALID_OUTPUT_MODE = 0x80420003,
	SAS_INVALID_SAMPLE_RATE = 0x80420004,
	SAS_BAD_ADDRESS = 0x80420005,
	SAS_INVALID_VOICE = 0x80420010,
	SAS_INVALID_NOISE_FREQ = 0x80420011,
	SAS_INVALID_PITCH = 0x80420012,
	SAS_INVALID_ADSR_CURVE_MODE = 0x80420013,
	SAS_INVALID_PARAMETER = 0x80420014,
	SAS_INVALID_LOOP_POS = 0x80420015,
	SAS_VOICE_PAUSED = 0x80420016,
	SAS_INVALID_VOLUME = 0x80420018,
	SAS_INVALID_ADSR_RATE = 0x80420019,
	SAS_REV_INVALID_TYPE = 0x80420020,
	SAS_REV_INVALID_FEEDBACK = 0x80420021,
	SAS_REV_INVALID_DELAY = 0x80420022,
	SAS_REV_INVALID_VOLUME = 0x80420023,
};

enum CurveMode : int {
	CURVE_LINEAR_INCREASE = 0,
	CURVE_LINEAR_DECREASE = 1,
	CURVE_LINEAR_BENT = 2,
	CURVE_EXPONENT_DECREASE = 3,
	CURVE_EXPONENT_INCREASE = 4,
	CURVE_DIRECT = 5,
};

// Guest address ranges the hardware can DMA from (RAM, VRAM, scratchpad).
bool valid_range(u32 addr, u32 size) {
	u32 a = addr & 0x3FFFFFFFu;
	u64 end = (u64)a + size;
	return (a >= 0x08000000 && end <= 0x0A000000) || (a >= 0x04000000 && end <= 0x04200000) ||
	       (a >= 0x00010000 && end <= 0x00014000);
}

inline s16 clamp_s16(int v) { return (s16)std::clamp(v, -32768, 32767); }

// ------------------------------------------------------------------ VAG ADPCM
// 28 samples per 16-byte block (PSX/PSP VAG format).
struct VagDecoder {
	void Start(u32 data, u32 vagSize, bool loopEnabled) {
		loopEnabled_ = loopEnabled;
		loopAtNextBlock_ = false;
		loopStartBlock_ = -1;
		numBlocks_ = (int)(vagSize / 16);
		end_ = numBlocks_ <= 0 || !valid_range(data, vagSize);
		data_ = data;
		read_ = data;
		curSample = 28;
		curBlock_ = -1;
		s1 = s2 = 0;
	}

	void DecodeBlock(const u8 *&readp) {
		if (curBlock_ == numBlocks_ - 1 || curBlock_ >= numBlocks_ || !valid_range(read_, 16)) {
			end_ = true;
			return;
		}
		static const u8 f[16][2] = {
			{0, 0}, {60, 0}, {115, 52}, {98, 55}, {122, 60}, {0, 0}, {0, 0}, {52, 0},
			{55, 2}, {60, 125}, {0, 0}, {0, 91}, {0, 0}, {2, 216}, {125, 6}, {0, 151},
		};
		const u8 *p = readp;
		int predict_nr = *p++;
		int shift_factor = predict_nr & 0xF;
		predict_nr >>= 4;
		int flags = *p++;
		if (flags == 7) { end_ = true; return; }
		if (flags == 6) loopStartBlock_ = curBlock_;
		else if (flags == 3 && loopEnabled_) loopAtNextBlock_ = true;

		int a1 = s1, a2 = s2;
		int coef1 = f[predict_nr][0], coef2 = -f[predict_nr][1];
		for (int i = 0; i < 28; i += 2) {
			u8 d = *p++;
			int sample1 = (s16)((d & 0x0F) << 12) >> shift_factor;
			int sample2 = (s16)((d & 0xF0) << 8) >> shift_factor;
			a2 = clamp_s16(sample1 + ((a1 * coef1 + a2 * coef2) >> 6));
			a1 = clamp_s16(sample2 + ((a2 * coef1 + a1 * coef2) >> 6));
			samples[i] = (s16)a2;
			samples[i + 1] = (s16)a1;
		}
		s1 = a1; s2 = a2;
		curSample = 0;
		curBlock_++;
		read_ += 16;
		readp = p;
	}

	void GetSamples(s16 *out, int n) {
		if (end_) { std::memset(out, 0, (size_t)n * sizeof(s16)); return; }
		const u8 *readp = gptr(read_);
		for (int i = 0; i < n; i++) {
			if (curSample == 28) {
				if (loopAtNextBlock_) {
					if (loopStartBlock_ < 0 || loopStartBlock_ >= numBlocks_) { end_ = true; }
					else {
						read_ = data_ + 16 * (u32)loopStartBlock_ + 16;
						readp = gptr(read_);
						curBlock_ = loopStartBlock_;
						loopAtNextBlock_ = false;
					}
				}
				DecodeBlock(readp);
				if (end_) {
					std::memset(&out[i], 0, (size_t)(n - i) * sizeof(s16));
					return;
				}
			}
			out[i] = samples[curSample++];
		}
	}

	bool End() const { return end_; }

	s16 samples[28]{};
	int curSample = 28;
	u32 data_ = 0, read_ = 0;
	int curBlock_ = -1, loopStartBlock_ = -1, numBlocks_ = 0;
	int s1 = 0, s2 = 0;
	bool loopEnabled_ = false, loopAtNextBlock_ = false, end_ = true;
};

// ------------------------------------------------------------------ ADSR
inline int simple_rate(int n) {
	n &= 0x7F;
	if (n == 0x7F) return 0;
	int rate = ((7 - (n & 0x3)) << 26) >> (n >> 2);
	return rate == 0 ? 1 : rate;
}
inline int exponent_rate(int n) {
	n &= 0x7F;
	if (n == 0x7F) return 0;
	int rate = ((7 - (n & 0x3)) << 24) >> (n >> 2);
	return rate == 0 ? 1 : rate;
}

struct ADSREnvelope {
	enum State : int { KEYON_STEP = -42, KEYON = -2, OFF = -1, ATTACK = 0, DECAY = 1, SUSTAIN = 2, RELEASE = 3 };

	int attackRate = 0, decayRate = 0, sustainRate = 0, sustainLevel = 0, releaseRate = 0;
	int attackType = CURVE_LINEAR_INCREASE, decayType = CURVE_LINEAR_DECREASE;
	int sustainType = CURVE_LINEAR_DECREASE, releaseType = CURVE_LINEAR_DECREASE;
	State state = OFF;
	s64 height = 0;

	void SetRate(int flag, int a, int d, int s, int r) {
		if (flag & 0x1) attackRate = a;
		if (flag & 0x2) decayRate = d;
		if (flag & 0x4) sustainRate = s;
		if (flag & 0x8) releaseRate = r;
	}
	void SetEnvelope(int flag, int a, int d, int s, int r) {
		if (flag & 0x1) attackType = a;
		if (flag & 0x2) decayType = d;
		if (flag & 0x4) sustainType = s;
		if (flag & 0x8) releaseType = r;
	}
	void SetSimpleEnvelope(u32 e1, u32 e2) {
		// Same bit-field decoding as PPSSPP (and the PSP's simple ADSR registers).
		int n = (int)(e1 >> 8) & 0x7F;
		attackRate = simple_rate(n);
		attackType = (e1 & 0x8000) == 0 ? CURVE_LINEAR_INCREASE : CURVE_LINEAR_BENT;
		n = (int)(e1 >> 4) & 0x0F;
		decayRate = n == 0 ? ENV_FREQ_MAX : 0x80000000u >> n;
		decayType = CURVE_EXPONENT_DECREASE;
		int stype = (int)((e2 >> 14) & 3);
		sustainRate = stype == CURVE_EXPONENT_DECREASE ? exponent_rate((int)(e2 >> 6)) : simple_rate((int)(e2 >> 6));
		sustainType = stype;
		int rn = (int)(e2 & 0x1F);
		releaseType = (e2 & 0x20) == 0 ? CURVE_LINEAR_DECREASE : CURVE_EXPONENT_DECREASE;
		if (rn == 31) releaseRate = 0;
		else if (releaseType == CURVE_LINEAR_DECREASE) releaseRate = rn == 30 ? ENV_HEIGHT_MAX : rn == 29 ? 1 : (int)(0x10000000u >> rn);
		else releaseRate = rn == 0 ? ENV_FREQ_MAX : (int)(0x80000000u >> rn);
		sustainLevel = ((int)(e1 & 0x0F) + 1) << 26;
	}
	void SetSustainLevel(int sl) { sustainLevel = sl; }

	void WalkCurve(int type, int rate) {
		s64 expDelta;
		switch (type) {
		case CURVE_LINEAR_INCREASE: height += rate; break;
		case CURVE_LINEAR_DECREASE: height -= rate; break;
		case CURVE_LINEAR_BENT:
			if (height <= (s64)ENV_HEIGHT_MAX * 3 / 4) height += rate; else height += rate / 4;
			break;
		case CURVE_EXPONENT_DECREASE:
			expDelta = height - ENV_HEIGHT_MAX;
			expDelta += (-expDelta * rate) >> 32;
			height = expDelta + ENV_HEIGHT_MAX - (rate + 3UL) / 4UL;
			break;
		case CURVE_EXPONENT_INCREASE:
			expDelta = height - ENV_HEIGHT_MAX;
			expDelta += (-expDelta * rate) >> 32;
			height = expDelta + 0x4000 + ENV_HEIGHT_MAX;
			break;
		case CURVE_DIRECT: height = rate; break;
		default: break;
		}
	}
	void SetState(State s) {
		if (height > ENV_HEIGHT_MAX) height = ENV_HEIGHT_MAX;
		state = s;
	}
	void Step() {
		switch (state) {
		case ATTACK:
			WalkCurve(attackType, attackRate);
			if (height >= ENV_HEIGHT_MAX || height < 0) SetState(DECAY);
			break;
		case DECAY:
			WalkCurve(decayType, decayRate);
			if (height < sustainLevel) SetState(SUSTAIN);
			break;
		case SUSTAIN:
			WalkCurve(sustainType, sustainRate);
			if (height <= 0) { height = 0; SetState(RELEASE); }
			break;
		case RELEASE:
			WalkCurve(releaseType, releaseRate);
			if (height <= 0) { height = 0; SetState(OFF); }
			break;
		case KEYON:
			height = 0;
			SetState(KEYON_STEP);
			break;
		case KEYON_STEP:
			height++;
			if (height >= 31) { height = 0; SetState(ATTACK); }
			break;
		case OFF:
		default: break;
		}
	}
	int GetHeight() const { return (int)(height > ENV_HEIGHT_MAX ? ENV_HEIGHT_MAX : height); }
	bool NeedsKeyOn() const { return state == KEYON; }
	bool HasEnded() const { return state == OFF; }
	void KeyOn() { SetState(KEYON); }
	void KeyOff() { SetState(RELEASE); }
	void End() { SetState(OFF); height = 0; }
};

// ------------------------------------------------------------------ voices / mixer
enum VoiceType { VT_OFF, VT_VAG, VT_NOISE };

struct Voice {
	bool playing = false, paused = false, on = false;
	VoiceType type = VT_OFF;
	u32 vagAddr = 0, vagSize = 0;
	u32 sampleFrac = 0;
	int pitch = PITCH_BASE;
	bool loop = false;
	int noiseFreq = 0;
	int volumeLeft = VOL_MAX, volumeRight = VOL_MAX, effectLeft = VOL_MAX, effectRight = VOL_MAX;
	s16 resampleHist[2]{};
	ADSREnvelope envelope;
	VagDecoder vag;

	void KeyOn() {
		envelope.KeyOn();
		if (type == VT_VAG) {
			if (!valid_range(vagAddr, vagSize)) return;
			vag.Start(vagAddr, vagSize, loop);
		}
		playing = true;
		on = true;
		paused = false;
		sampleFrac = 0;
	}
	void KeyOff() { on = false; envelope.KeyOff(); }
};

struct SasState {
	int grainSize = 0;
	int sampleRate = 44100;
	int outputMode = 0;
	Voice voices[VOICES];
	s32 mix[2 * MAX_GRAIN]{};
	s32 send[2 * MAX_GRAIN]{};
	s16 sendProcessed[2 * MAX_GRAIN]{};
	s16 mixTemp[4 * MAX_GRAIN + 2 + 16]{};
	// Waveform effect (reverb/delay) is not implemented; dry and wet mix levels are honored.
	int effectType = -1, effectDelay = 0, effectFeedback = 0;
	int effectLeft = 0, effectRight = 0, dryOn = 1, wetOn = 0;

	void Reset() {
		grainSize = 0;
		for (Voice &v : voices) v = Voice{};
		effectType = -1; effectDelay = effectFeedback = 0;
		effectLeft = effectRight = 0; dryOn = 1; wetOn = 0;
		std::memset(mix, 0, sizeof(mix));
		std::memset(send, 0, sizeof(send));
		std::memset(sendProcessed, 0, sizeof(sendProcessed));
		std::memset(mixTemp, 0, sizeof(mixTemp));
	}

	void SetGrain(int n) {
		grainSize = n;
		std::memset(mix, 0, sizeof(mix));
		std::memset(send, 0, sizeof(send));
		std::memset(sendProcessed, 0, sizeof(sendProcessed));
	}

	void MixVoice(Voice &v) {
		if (v.type == VT_VAG && !v.vagAddr) return;
		int delay = 0;
		if (v.envelope.NeedsKeyOn()) {
			delay = (32 * (u32)v.pitch) >> PITCH_SHIFT;
			delay++;   // VAG has one extra sample of delay
			if (delay > grainSize) delay = grainSize;
		}
		mixTemp[0] = v.resampleHist[0];
		mixTemp[1] = v.resampleHist[1];
		int voicePitch = v.pitch;
		u32 sampleFrac = v.sampleFrac;
		int samplesToRead = (int)((sampleFrac + (u32)voicePitch * (u32)std::max(0, grainSize - delay)) >> PITCH_SHIFT);
		samplesToRead = std::clamp(samplesToRead, 0, (int)(sizeof(mixTemp) / sizeof(mixTemp[0])) - 2 - 2);
		int readPos = 2;
		if (v.envelope.NeedsKeyOn()) {
			readPos = 0;
			samplesToRead = std::min(samplesToRead + 2, (int)(sizeof(mixTemp) / sizeof(mixTemp[0])) - 2);
		}
		int tempPos = readPos + samplesToRead;
		if (v.type == VT_VAG) v.vag.GetSamples(&mixTemp[readPos], samplesToRead);
		else std::memset(&mixTemp[readPos], 0, (size_t)samplesToRead * sizeof(s16));
		for (int i = 0; i < delay; i++) v.envelope.Step();

		const bool needsInterp = voicePitch != PITCH_BASE || (sampleFrac & PITCH_MASK) != 0;
		for (int i = delay; i < grainSize; i++) {
			const int16_t *s = mixTemp + (sampleFrac >> PITCH_SHIFT);
			int sample = s[0];
			if (needsInterp) {
				int f = sampleFrac & PITCH_MASK;
				sample = s[0] - (((s[0] - s[1]) * f) >> PITCH_SHIFT);
			}
			sampleFrac += (u32)voicePitch;

			int envValue = std::max(v.envelope.GetHeight(), 0);
			v.envelope.Step();
			envValue = (envValue + (1 << 14)) >> 15;
			sample = ((sample * envValue) + (1 << 14)) >> 15;
			mix[i * 2] += (sample * v.volumeLeft) >> 12;
			mix[i * 2 + 1] += (sample * v.volumeRight) >> 12;
			send[i * 2] += (sample * v.effectLeft) >> 12;
			send[i * 2 + 1] += (sample * v.effectRight) >> 12;
		}
		v.resampleHist[0] = mixTemp[tempPos - 2];
		v.resampleHist[1] = mixTemp[tempPos - 1];
		v.sampleFrac = sampleFrac - (u32)(tempPos - 2) * PITCH_BASE;
		if (v.type == VT_VAG && v.vag.End()) v.envelope.End();
		if (v.envelope.HasEnded()) {
			v.playing = false;
			v.on = false;
		}
	}

	// Apply the wet send levels without a reverb: the game selects effect type -1 (off) at start-up.
	void ApplyWet() {
		int lv = (u16)(effectLeft << 3), rv = (u16)(effectRight << 3);
		for (int i = 0; i < grainSize * 2; i += 2) {
			sendProcessed[i] = clamp_s16((clamp_s16(send[i]) * lv) >> 15);
			sendProcessed[i + 1] = clamp_s16((clamp_s16(send[i + 1]) * rv) >> 15);
		}
	}

	void MixTo(u32 outAddr) {
		for (int i = 0; i < VOICES; i++)
			if (voices[i].playing && !voices[i].paused) MixVoice(voices[i]);
		const bool dry = dryOn != 0, wet = wetOn != 0;
		if (wet) ApplyWet();
		u32 outBytes = (u32)(outputMode == 0 ? 4 : 8) * (u32)grainSize;
		if (grainSize <= 0 || !valid_range(outAddr, outBytes)) {
			std::memset(mix, 0, sizeof(mix));
			std::memset(send, 0, sizeof(send));
			return;
		}
		s16 *out = (s16 *)gptr(outAddr);
		if (outputMode == 0) {
			for (int i = 0; i < grainSize * 2; i += 2) {
				int l = 0, r = 0;
				if (dry) { l += mix[i]; r += mix[i + 1]; }
				if (wet) { l += sendProcessed[i]; r += sendProcessed[i + 1]; }
				*out++ = clamp_s16(l);
				*out++ = clamp_s16(r);
			}
		} else {
			s16 *outL = out + grainSize * 0, *outR = out + grainSize * 1;
			s16 *outSL = out + grainSize * 2, *outSR = out + grainSize * 3;
			for (int i = 0; i < grainSize * 2; i += 2) {
				*outL++ = clamp_s16(mix[i]);
				*outR++ = clamp_s16(mix[i + 1]);
				*outSL++ = clamp_s16(send[i]);
				*outSR++ = clamp_s16(send[i + 1]);
			}
		}
		std::memset(mix, 0, sizeof(mix));
		std::memset(send, 0, sizeof(send));
	}
};

SasState g_sas;

bool valid_voice(int v) { return v >= 0 && v < VOICES; }

}  // namespace

// ------------------------------------------------------------------ HLE
HLE(sceSasCore, __sceSasInit) {
	int grain = (int)ARG(1), voices = (int)ARG(2), outmode = (int)ARG(3), rate = (int)ARG(4);
	if (!gvalid(ARG(0)) || (ARG(0) & 0x3F)) { RET(SAS_BAD_ADDRESS); return; }
	if (voices <= 0 || voices > VOICES) { RET(SAS_INVALID_MAX_VOICES); return; }
	if (grain < 0x40 || grain > MAX_GRAIN || (grain & 0x1F)) { RET(SAS_INVALID_GRAIN); return; }
	if (outmode != 0 && outmode != 1) { RET(SAS_INVALID_OUTPUT_MODE); return; }
	if (rate != 44100) { RET(SAS_INVALID_SAMPLE_RATE); return; }
	g_sas.Reset();
	g_sas.SetGrain(grain);
	g_sas.sampleRate = rate;
	g_sas.outputMode = outmode;
	rt_log(LOG_AUDIO, "SasInit(core %08x, grain %d, voices %d, outmode %d, %d Hz)", ARG(0), grain, voices, outmode, rate);
	RET(0);
}

HLE(sceSasCore, __sceSasCore) {
	u32 out = ARG(1);
	u32 bytes = (u32)(g_sas.outputMode == 0 ? 4 : 8) * (u32)g_sas.grainSize;
	if (!valid_range(out, bytes)) { RET(SAS_INVALID_PARAMETER); return; }
	g_sas.MixTo(out);
	RET(0);
}

HLE(sceSasCore, __sceSasGetEndFlag) {
	u32 mask = 0;
	for (int i = 0; i < VOICES; i++)
		if (!g_sas.voices[i].playing) mask |= 1u << i;
	RET(mask);
}

HLE(sceSasCore, __sceSasSetVoice) {
	int vn = (int)ARG(1);
	u32 addr = ARG(2);
	int size = (int)ARG(3), loop = (int)ARG(4);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	if (size <= 0 || (size & 0xF)) { RET(SAS_INVALID_PARAMETER); return; }
	if (loop != 0 && loop != 1) { RET(SAS_INVALID_LOOP_POS); return; }
	Voice &v = g_sas.voices[vn];
	bool reset = v.type != VT_VAG || v.vagAddr != addr || v.vagSize != (u32)size || v.loop != (loop != 0);
	v.type = VT_VAG;
	v.vagAddr = addr;
	v.vagSize = (u32)size;
	v.loop = loop != 0;
	if (v.on) v.playing = true;
	if (reset) v.vag.Start(addr, (u32)size, loop != 0);
	RET(0);
}

HLE(sceSasCore, __sceSasSetPitch) {
	int vn = (int)ARG(1), pitch = (int)ARG(2);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	if (pitch < PITCH_MIN || pitch > PITCH_MAX) { RET(SAS_INVALID_PITCH); return; }
	g_sas.voices[vn].pitch = pitch;
	RET(0);
}

HLE(sceSasCore, __sceSasSetVolume) {
	int vn = (int)ARG(1);
	int l = (int)ARG(2), r = (int)ARG(3), el = (int)ARG(4), er = (int)ARG(5);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	if (std::abs(l) > VOL_MAX || std::abs(r) > VOL_MAX || std::abs(el) > VOL_MAX || std::abs(er) > VOL_MAX) {
		RET(SAS_INVALID_VOLUME);
		return;
	}
	Voice &v = g_sas.voices[vn];
	v.volumeLeft = l; v.volumeRight = r; v.effectLeft = el; v.effectRight = er;
	RET(0);
}

HLE(sceSasCore, __sceSasSetSL) {
	int vn = (int)ARG(1);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	g_sas.voices[vn].envelope.SetSustainLevel((int)ARG(2));
	RET(0);
}

HLE(sceSasCore, __sceSasSetADSR) {
	int vn = (int)ARG(1), flag = (int)ARG(2);
	int a = (int)ARG(3), d = (int)ARG(4), s = (int)ARG(5), r = (int)ARG(6);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	int invalid = (a < 0 ? 1 : 0) | (d < 0 ? 2 : 0) | (s < 0 ? 4 : 0) | (r < 0 ? 8 : 0);
	if (invalid & flag) { RET(SAS_INVALID_ADSR_RATE); return; }
	g_sas.voices[vn].envelope.SetRate(flag, a, d, s, r);
	RET(0);
}

HLE(sceSasCore, __sceSasSetADSRmode) {
	int vn = (int)ARG(1), flag = (int)ARG(2);
	int a = (int)(ARG(3) & 0x7FFFFFFFu), d = (int)(ARG(4) & 0x7FFFFFFFu);
	int s = (int)(ARG(5) & 0x7FFFFFFFu), r = (int)(ARG(6) & 0x7FFFFFFFu);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	int invalid = 0;
	if (a > 5 || (a & 1) != 0) invalid |= 1;
	if (d > 5 || (d & 1) != 1) invalid |= 2;
	if (s > 5) invalid |= 4;
	if (r > 5 || (r & 1) != 1) invalid |= 8;
	if (invalid & flag) { RET(SAS_INVALID_ADSR_CURVE_MODE); return; }
	g_sas.voices[vn].envelope.SetEnvelope(flag, a, d, s, r);
	RET(0);
}

HLE(sceSasCore, __sceSasSetSimpleADSR) {
	int vn = (int)ARG(1);
	u32 e1 = ARG(2), e2 = ARG(3);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	if ((e2 >> 13) & 1) { RET(SAS_INVALID_ADSR_CURVE_MODE); return; }
	g_sas.voices[vn].envelope.SetSimpleEnvelope(e1 & 0xFFFF, e2 & 0xFFFF);
	RET(0);
}

HLE(sceSasCore, __sceSasSetKeyOn) {
	int vn = (int)ARG(1);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	Voice &v = g_sas.voices[vn];
	if (v.paused || v.on) { RET(SAS_VOICE_PAUSED); return; }
	v.KeyOn();
	RET(0);
}

HLE(sceSasCore, __sceSasSetKeyOff) {
	int vn = (int)ARG(1);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	Voice &v = g_sas.voices[vn];
	if (v.paused || !v.on) { RET(SAS_VOICE_PAUSED); return; }   // KeyOff on an already-off voice is harmless
	v.KeyOff();
	RET(0);
}

HLE(sceSasCore, __sceSasSetNoise) {
	int vn = (int)ARG(1), freq = (int)ARG(2);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	if (freq < 0 || freq >= 64) { RET(SAS_INVALID_NOISE_FREQ); return; }
	g_sas.voices[vn].type = VT_NOISE;
	g_sas.voices[vn].noiseFreq = freq;
	RET(0);
}

HLE(sceSasCore, __sceSasGetEnvelopeHeight) {
	int vn = (int)ARG(1);
	if (!valid_voice(vn)) { RET(SAS_INVALID_VOICE); return; }
	RET((u32)g_sas.voices[vn].envelope.GetHeight());
}

// Reverb registers: the game sets type -1 (off) and zero send volumes. The dry/wet
// switches and send levels are honored; the reverb presets are not implemented.
HLE(sceSasCore, __sceSasRevVON) {
	g_sas.dryOn = ARG(1) != 0;
	g_sas.wetOn = ARG(2) != 0;
	RET(0);
}
HLE(sceSasCore, __sceSasRevEVOL) {
	u32 l = ARG(1), r = ARG(2);
	if (l <= 0x1000 && r <= 0x1000) { g_sas.effectLeft = (int)l; g_sas.effectRight = (int)r; RET(0); return; }
	RET(SAS_REV_INVALID_VOLUME);
}
HLE(sceSasCore, __sceSasRevType) {
	int type = (int)ARG(1);
	if (type < -1 || type > 8) { RET(SAS_REV_INVALID_TYPE); return; }
	g_sas.effectType = type;
	RET(0);
}
HLE(sceSasCore, __sceSasRevParam) {
	int d = (int)ARG(1), f = (int)ARG(2);
	if (d < 0 || d >= 128 || f < 0 || f >= 128) { RET(SAS_REV_INVALID_DELAY); return; }
	g_sas.effectDelay = d; g_sas.effectFeedback = f;
	RET(0);
}
