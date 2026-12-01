#ifndef DIGI_DECODERS_H
#define DIGI_DECODERS_H

// RESONIK R5: RTTY, NAVTEX (SITOR-B) and PSK31 decoders for the radio's
// audio, as plain C++ with no Arduino dependencies so they are tested on
// the host. Each takes samples at a fixed rate, with no DC (the page takes
// the ADC's level off), and the audio frequency of the signal (the page
// finds it on its spectrum).
//
// RTTY: two tone filters one bit long, start-bit framing, ITA2 with
// unshift-on-space. Both polarities are decoded at once and the one with
// fewer framing errors is shown, so LSB, USB and reversed stations all read.
// NAVTEX: 100 baud, 170 Hz shift, a bit clock from the tone transitions,
// CCIR 476 (4 of 7 bits set) with its time-diversity copy five characters
// earlier used when the first one is spoiled; the two copies also keep the
// reading in step.
// PSK31: carrier mixed to zero, filtered one symbol long, sampled where the
// symbol is strongest, phase reversal = 0, varicode between "00" gaps.

#include <stdint.h>
#include <math.h>
#include <string.h>

namespace Digi {

static const int TEXT_MAX = 120;

// The whole text, line breaks kept: the last `size` characters in a ring the
// page provides, for reading back on the radio and for the browser. A head
// line (mode, frequency, time) is written before the first character that
// follows each start of a decoder, so a start that hears nothing leaves no
// trace. Holds printable ASCII and '\n' only, at most one empty line in a row.
struct Log
{
  char *buf = nullptr;
  uint32_t size = 0;
  uint32_t total = 0;              // Characters ever written
  uint8_t breaks = 1;              // Line breaks at the end (1: at a line start)
  char head[72] = "";              // Written before the next character
  void raw(char c) { buf[total % size] = c; total++; }
  void put(char c)
  {
    if(!buf || !size) return;
    if(c == '\n') { if(breaks < 2 && !head[0]) { raw(c); breaks++; } return; }
    if(c < 32 || c > 126) return;
    if(head[0])
    {
      if(c == ' ') return;
      while(total && breaks < 2) { raw('\n'); breaks++; }
      for(const char *h = head; *h; h++) raw(*h);
      raw('\n');
      head[0] = '\0';
    }
    raw(c);
    breaks = 0;
  }
  uint32_t first() const { return(total > size ? total - size : 0); }
  char at(uint32_t i) const { return(buf[i % size]); }
};

// Text kept for the screen: the last TEXT_MAX characters, one line
struct Text
{
  char buf[TEXT_MAX + 1];
  int len = 0;
  uint32_t count = 0;              // Characters ever added (to spot news)
  Log *log = nullptr;              // The whole text goes there too
  void clear() { len = 0; buf[0] = '\0'; }
  void put(char c)
  {
    if(log) log->put(c);
    if(c == '\r') return;
    if(c == '\n') c = ' ';
    if(c == ' ' && len && buf[len - 1] == ' ') return;
    if(len >= TEXT_MAX) { memmove(buf, buf + 1, TEXT_MAX - 1); len = TEXT_MAX - 1; }
    buf[len++] = c;
    buf[len] = '\0';
    count++;
  }
};

// A tone filter: mixes the tone to zero and averages over n samples
struct ToneFilter
{
  float c = 1, s = 0, dc = 1, ds = 0;   // Oscillator and its step
  float *re = nullptr, *im = nullptr;
  int n = 0, pos = 0;
  float sumRe = 0, sumIm = 0;
  float store[2 * 400];
  void begin(float fs, float hz, int len)
  {
    if(len > 400) len = 400;
    n = len; pos = 0; sumRe = sumIm = 0;
    re = store; im = store + 400;
    memset(store, 0, sizeof(store));
    setFreq(fs, hz);
  }
  void setFreq(float fs, float hz) { dc = cosf(2 * (float)M_PI * hz / fs); ds = sinf(2 * (float)M_PI * hz / fs); }
  float push(float x)
  {
    float r = x * c, i = -x * s;
    float nc = c * dc - s * ds, ns = c * ds + s * dc;
    c = nc; s = ns;
    sumRe += r - re[pos]; sumIm += i - im[pos];
    re[pos] = r; im[pos] = i;
    if(++pos >= n) { pos = 0; float g = 1.5f - 0.5f * (c * c + s * s); c *= g; s *= g; }
    return(sqrtf(sumRe * sumRe + sumIm * sumIm) / n);
  }
};

//
// RTTY
//
class Rtty
{
public:
  void begin(float fs, float baud, float shift, float centre)
  {
    this->fs = fs; this->baud = baud; this->shift = shift;
    spb = fs / baud;
    int len = (int)(spb + 0.5f);
    mark.begin(fs, centre + shift / 2, len);
    space.begin(fs, centre - shift / 2, len);
    for(int p = 0; p < 2; p++) { fr[p] = Framer(); fr[p].spb = spb; }
    text.clear();
    score[0] = score[1] = 0;
    pick = 0;
  }
  void setCentre(float centre) { mark.setFreq(fs, centre + shift / 2); space.setFreq(fs, centre - shift / 2); }
  void push(const int16_t *x, int n)
  {
    for(int i = 0; i < n; i++)
    {
      float m = mark.push(x[i]), s = space.push(x[i]);
      // Each tone against its own recent peak, so a faded tone still counts
      mPk = m > mPk ? m : mPk * 0.9995f;
      sPk = s > sPk ? s : sPk * 0.9995f;
      float d = m / (mPk + 1e-3f) - s / (sPk + 1e-3f);
      level = (m + s) * 0.001f + level * 0.999f;
      for(int p = 0; p < 2; p++)
      {
        int code = fr[p].push(p ? -d : d);
        if(code != -1) score[p] *= 0.97f;   // Per character, about the last 30
        if(code == -2) score[p] -= 1.0f;
        else if(code >= 0)
        {
          score[p] += 1.0f;
          // The polarity with clearly fewer framing errors is shown
          if(score[p] > score[1 - p] + 3.0f) pick = p;
          if(p == pick) out(p, code);
        }
      }
    }
  }
  Text text;
  float level = 0;
  bool reversed() const { return(pick == 1); }

private:
  struct Framer
  {
    float spb = 132;
    float prev = 1, t = 0;
    int state = 0, bits = 0, k = 0;
    // Returns a 5-bit code, -2 for a framing error, -1 for nothing yet
    int push(float d)
    {
      int r = -1;
      if(state == 0)
      {
        if(prev > 0 && d <= 0) { state = 1; t = 0; }   // Mark to space: a start bit?
      }
      else
      {
        t += 1;
        float at = (k + 0.5f) * spb;
        if(t >= at)
        {
          bool one = d > 0;
          if(k == 0) { if(one) state = 0; else { bits = 0; k = 1; } }
          else if(k <= 5) { if(one) bits |= 1 << (k - 1); k++; }
          else { r = one ? bits : -2; state = 0; k = 0; }
          if(state == 0) k = 0;
        }
      }
      prev = d;
      return(r);
    }
  };
  float fs = 6000, baud = 45.45f, shift = 170, spb = 132;
  ToneFilter mark, space;
  Framer fr[2];
  float score[2] = { 0, 0 };
  int pick = 0;
  float mPk = 0, sPk = 0;
  bool figs[2] = { false, false };

  void out(int p, int code)
  {
    static const char ltrs[32] = { 0, 'E', '\n', 'A', ' ', 'S', 'I', 'U', '\r', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
      'T', 'Z', 'L', 'W', 'H', 'Y', 'P', 'Q', 'O', 'B', 'G', 0, 'M', 'X', 'V', 0 };
    static const char fig[32] = { 0, '3', '\n', '-', ' ', '\'', '8', '7', '\r', '$', '4', '\'', ',', '!', ':', '(',
      '5', '+', ')', '2', '#', '6', '0', '1', '9', '?', '&', 0, '.', '/', '=', 0 };
    if(code == 0x1B) { figs[p] = true; return; }
    if(code == 0x1F) { figs[p] = false; return; }
    char c = figs[p] ? fig[code] : ltrs[code];
    if(code == 0x04) figs[p] = false;          // Unshift on space
    if(c) text.put(c);
  }
};

//
// NAVTEX (SITOR-B, CCIR 476)
//
class Navtex
{
public:
  void begin(float fs, float centre)
  {
    this->fs = fs;
    spb = fs / 100.0f;
    int len = (int)(spb + 0.5f);
    mark.begin(fs, centre + 85, len);
    space.begin(fs, centre - 85, len);
    phase = 0; rate = 0; yPrev = 0; yMid = 0; midTaken = false;
    mPk = sPk = 0;
    nbits = 0; synced = false; figs = false; sinceSync = 0;
    inverted = false; searches = 0; align = 0; weak = 0;
    text.clear();
    buildTables();
  }
  void setCentre(float centre) { mark.setFreq(fs, centre + 85); space.setFreq(fs, centre - 85); }
  void push(const int16_t *x, int n)
  {
    for(int i = 0; i < n; i++)
    {
      float m = mark.push(x[i]), s = space.push(x[i]);
      mPk = m > mPk ? m : mPk * 0.999f;
      sPk = s > sPk ? s : sPk * 0.999f;
      float d = m / (mPk + 1e-3f) - s / (sPk + 1e-3f);
      level = (m + s) * 0.001f + level * 0.999f;
      // R5: bit clock by the Gardner rule. The tone filters are one bit long,
      // so between two different bits the difference crosses zero half way:
      // the value there says how early or late the bits are taken. The old
      // clock moved on every zero crossing, and noise made extra crossings
      // that slipped it by a whole bit (23 Nov tests, 16806.5 kHz).
      phase += 1.0f / spb;
      if(!midTaken && phase >= 0.5f) { yMid = d; midTaken = true; }
      if(phase >= 1.0f)
      {
        phase -= 1.0f;
        midTaken = false;
        float e = (yPrev - d) * yMid;
        e = e > 1 ? 1 : e < -1 ? -1 : e;
        // Once in step, a second term learns a steady difference of rate
        // (sound taken a little fast or slow), up to 2 %. Not before: while
        // the clock is still being pulled in, it would learn the pull.
        if(synced) rate += e * 0.0003f;
        rate = rate > 0.02f ? 0.02f : rate < -0.02f ? -0.02f : rate;
        phase -= e * (synced ? 0.03f : 0.04f) + rate;
        yPrev = d;
        takeBit(d);
      }
    }
  }
  Text text;
  float level = 0;
  bool synced = false;

private:
  float fs = 6000, spb = 60, phase = 0, rate = 0;
  float yPrev = 0, yMid = 0;       // Last bit's value and the one half a bit before this
  bool midTaken = false;
  ToneFilter mark, space;
  float mPk = 0, sPk = 0;
  static const int HIST = 256;
  int8_t hist[HIST];               // Bit history, +1 mark (B), -1 space (Y)
  int nbits = 0;                   // Bits stored
  int align = 0;                   // Bit number of alpha (RX) characters, mod 14
  int sinceSync = 0;
  int weak = 0;                    // Checks in a row with the copies disagreeing
  bool figs = false;
  bool inverted = false;
  int searches = 0;
  char ltrs[128], fgs[128];

  void buildTables()
  {
    memset(ltrs, 0, sizeof(ltrs)); memset(fgs, 0, sizeof(fgs));
    static const struct { uint8_t c; char l, f; } t[] = {
      {0x17,'J','\''},{0x1B,'F','!'},{0x1D,'C',':'},{0x1E,'K','('},{0x27,'W','2'},{0x2B,'Y','6'},{0x2D,'P','0'},
      {0x2E,'Q','1'},{0x35,'G','&'},{0x39,'M','.'},{0x3A,'X','/'},{0x3C,'V',';'},{0x47,'A','-'},{0x4B,'S','\a'},
      {0x4D,'I','8'},{0x4E,'U','7'},{0x53,'D','$'},{0x55,'R','4'},{0x56,'E','3'},{0x59,'N',','},{0x5C,' ',' '},
      {0x63,'Z','"'},{0x65,'L',')'},{0x69,'H','#'},{0x6C,'\n','\n'},{0x71,'O','9'},{0x72,'B','?'},{0x74,'T','5'},
      {0x78,'\r','\r'},
    };
    for(unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) { ltrs[t[i].c] = t[i].l; fgs[t[i].c] = t[i].f; }
  }
  static const int LTRS = 0x5A, FIGS = 0x36, ALPHA = 0x0F, REP = 0x66, BETA = 0x33, C32 = 0x6A;
  static bool valid(int c) { int n = 0; for(int i = 0; i < 7; i++) n += (c >> i) & 1; return(n == 4); }
  // The 7-bit code whose first bit is bit number j (first sent = lowest bit)
  int codeAbs(int j) const
  {
    int c = 0;
    for(int i = 0; i < 7; i++) if(hist[(j + i) % HIST] > 0) c |= 1 << i;
    return(c);
  }
  // How well alignment a reads the last eight RX characters before bit `end`:
  // a character counts when its DX copy, 35 bits earlier, is the same valid
  // code, or when it is the alpha of the phasing (rep in DX before it)
  int agree(int a, int end) const
  {
    int j = end - 7;
    j -= ((j - a) % 14 + 14) % 14;
    int n = 0;
    for(int k = 0; k < 8; k++, j -= 14)
    {
      int c = codeAbs(j);
      if(!valid(c)) continue;
      if(c == ALPHA) { if(codeAbs(j - 7) == REP) n++; }
      else if(c != REP && codeAbs(j - 35) == c) n++;
    }
    return(n);
  }

  void takeBit(float d)
  {
    hist[nbits % HIST] = (d > 0) != inverted ? 1 : -1;
    nbits++;
    if(nbits < 160) return;
    if(!synced)
    {
      // Look for the alpha stream: the offset (mod 14) with the most valid
      // characters whose copy, five characters (35 bits) earlier, matches
      if(nbits % 7) return;
      int best = -1, bestScore = 0;
      for(int a = 0; a < 14; a++)
      {
        int score = 0, reps = 0;
        for(int j = nbits - 7; j >= nbits - 120; j--)
        {
          if(j % 14 != a) continue;
          int c = codeAbs(j);
          if(!valid(c)) continue;
          score++;
          int r = codeAbs(j - 35);
          if(r == c && c != ALPHA && c != REP) reps++;
          else if(c == ALPHA && codeAbs(j - 7) == REP) reps++;
        }
        if(reps >= 3 && score + reps > bestScore) { bestScore = score + reps; best = a; }
      }
      if(best >= 0 && bestScore >= 10) { synced = true; align = best; sinceSync = 0; weak = 0; }
      // Nothing valid this way round for a while: try the other polarity
      else if(++searches >= 40) { searches = 0; inverted = !inverted; for(int i = 0; i < HIST; i++) hist[i] = -hist[i]; }
      return;
    }
    // One alpha character every 14 bits, once all 7 bits of it are in
    int j = nbits - 7;
    if(j % 14 != align) return;
    // R5: the two copies of each character keep the reading in step. When
    // they stop agreeing (a bit slipped: a fade, a gap in the sound) and
    // another alignment reads well, move to it; when none does for about a
    // second, the signal is gone: stop and search again, rather than print
    // random letters for ever as before.
    if(agree(align, nbits) <= 1)
    {
      int best = -1, bestN = 3;
      for(int a = 0; a < 14; a++)
      {
        if(a == align) continue;
        int n = agree(a, nbits);
        if(n > bestN) { bestN = n; best = a; }
      }
      if(best >= 0) { align = best; weak = 0; return; }
      if(++weak >= 8) { synced = false; searches = 0; return; }
    }
    else weak = 0;
    int c = codeAbs(j);
    if(!valid(c))
    {
      int r = codeAbs(j - 35);
      c = valid(r) ? r : -1;
    }
    if(c < 0) { if(++sinceSync > 20) synced = false; text.put('_'); return; }
    sinceSync = 0;
    if(c == LTRS) { figs = false; return; }
    if(c == FIGS) { figs = true; return; }
    if(c == ALPHA || c == REP || c == BETA || c == C32) return;
    char ch = figs ? fgs[c] : ltrs[c];
    if(ch == '\a') return;
    if(ch) text.put(ch);
  }
};

//
// PSK31 (BPSK, 31.25 baud, varicode)
//
class Psk31
{
public:
  void begin(float fs, float carrier)
  {
    this->fs = fs;
    spb = fs / 31.25f;
    n = (int)(spb + 0.5f);
    if(n > 400) n = 400;
    freq = carrier;
    memset(re, 0, sizeof(re)); memset(im, 0, sizeof(im));
    pos = 0; sRe = sIm = 0; ph = 0; t = 0;
    for(int i = 0; i < 16; i++) bins[i] = 0;
    pRe = pIm = 0; code = 0; zeros = 0;
    quality = 0;
    text.clear();
  }
  void setCarrier(float hz) { freq = hz; }
  float carrier() const { return(freq); }
  void push(const int16_t *x, int count)
  {
    for(int i = 0; i < count; i++)
    {
      ph += 2 * (float)M_PI * freq / fs;
      if(ph > (float)M_PI) ph -= 2 * (float)M_PI;
      float r = x[i] * cosf(ph), q = -x[i] * sinf(ph);
      sRe += r - re[pos]; sIm += q - im[pos];
      re[pos] = r; im[pos] = q;
      if(++pos >= n) pos = 0;
      // Strength by position in the symbol (16 bins), slowly averaged:
      // the symbol is sampled in the strongest bin
      float a = sRe * sRe + sIm * sIm;
      int b = (int)(t * 16 / spb);
      if(b > 15) b = 15;
      bins[b] = bins[b] * 0.99f + a * 0.01f;
      if(b == best)
      {
        if(!taken) { symbol(sRe, sIm); taken = true; }
      }
      else taken = false;
      t += 1;
      if(t >= spb)
      {
        t -= spb;
        int m = 0;
        for(int k = 1; k < 16; k++) if(bins[k] > bins[m]) m = k;
        best = m;
      }
    }
  }
  Text text;
  float quality = 0;               // 0..1: how cleanly the phases are 0 or 180 degrees

private:
  float fs = 6000, spb = 192, freq = 1000, ph = 0, t = 0;
  int n = 192, pos = 0, best = 0;
  bool taken = false;
  float re[400], im[400], sRe = 0, sIm = 0;
  float bins[16];
  float pRe = 0, pIm = 0;
  uint32_t code = 0;
  int zeros = 0;

  void symbol(float r, float q)
  {
    // Phase change from the previous symbol
    float dRe = r * pRe + q * pIm, dIm = q * pRe - r * pIm;
    pRe = r; pIm = q;
    float mag = sqrtf(dRe * dRe + dIm * dIm) + 1e-6f;
    int bit = dRe > 0 ? 1 : 0;
    // Carrier tracking from the residual phase (folded to the nearest of 0, 180)
    float sRe2 = bit ? dRe : -dRe, sIm2 = bit ? dIm : -dIm;
    float err = atan2f(sIm2, sRe2);
    freq += err * fs / (2 * (float)M_PI * spb) * 0.08f;
    quality = quality * 0.95f + 0.05f * (fabsf(dRe) / mag);
    if(bit) { zeros = 0; code = (code << 1) | 1; if(code > 0x3FF) code = 0x3FF; }
    else if(++zeros == 2) { if(code) put(code); code = 0; }
    else if(zeros == 1) code <<= 1;
  }
  void put(uint32_t c)
  {
    // The code was shifted once for its first trailing zero
    c >>= 1;
    static const uint16_t vari[128] = {
    0x2AB, 0x2DB, 0x2ED, 0x377, 0x2EB, 0x35F, 0x2EF, 0x2FD,
    0x2FF, 0x0EF, 0x01D, 0x36F, 0x2DD, 0x01F, 0x375, 0x3AB,
    0x2F7, 0x2F5, 0x3AD, 0x3AF, 0x35B, 0x36B, 0x36D, 0x357,
    0x37B, 0x37D, 0x3B7, 0x355, 0x35D, 0x3BB, 0x2FB, 0x37F,
    0x001, 0x1FF, 0x15F, 0x1F5, 0x1DB, 0x2D5, 0x2BB, 0x17F,
    0x0FB, 0x0F7, 0x16F, 0x1DF, 0x075, 0x035, 0x057, 0x1AF,
    0x0B7, 0x0BD, 0x0ED, 0x0FF, 0x177, 0x15B, 0x16B, 0x1AD,
    0x1AB, 0x1B7, 0x0F5, 0x1BD, 0x1ED, 0x055, 0x1D7, 0x2AF,
    0x2BD, 0x07D, 0x0EB, 0x0AD, 0x0B5, 0x077, 0x0DB, 0x0FD,
    0x155, 0x07F, 0x1FD, 0x17D, 0x0D7, 0x0BB, 0x0DD, 0x0AB,
    0x0D5, 0x1DD, 0x0AF, 0x06F, 0x06D, 0x157, 0x1B5, 0x15D,
    0x175, 0x17B, 0x2AD, 0x1F7, 0x1EF, 0x1FB, 0x2BF, 0x16D,
    0x2DF, 0x00B, 0x05F, 0x02F, 0x02D, 0x003, 0x03D, 0x05B,
    0x02B, 0x00D, 0x1EB, 0x0BF, 0x01B, 0x03B, 0x00F, 0x007,
    0x03F, 0x1BF, 0x015, 0x017, 0x005, 0x037, 0x07B, 0x06B,
    0x0DF, 0x05D, 0x1D5, 0x2B7, 0x1BB, 0x2B5, 0x2D7, 0x3B5,
    };
    if(quality < 0.6f) return;     // Squelch: noise prints nothing
    for(int i = 0; i < 128; i++) if(vari[i] == c)
    {
      if(i == '\n' || (i >= 32 && i < 127)) text.put((char)i);
      return;
    }
  }
};

//
// WEFAX (radiofax): 120 lines a minute, IOC 576, black 1500 Hz, white
// 2300 Hz. The frequency of the carrier is measured sample by sample and
// averaged into 300 pixels a line; phasing lines (black with a short white
// pulse at the line start) set where a line begins.
//
class Wefax
{
public:
  static const int W = 300;          // Pixels per line kept
  static const int LINES = 128;      // Lines kept
  void begin(float fs)
  {
    this->fs = fs;
    spl = fs * 0.5f;                 // Samples per line
    ph = 0; pRe = 1; pIm = 0;
    for(int i = 0; i < 4; i++) { bRe[i] = bIm[i] = 0; }
    bPos = 0; aRe = aIm = 0;
    t = 0; px = 0; acc = 0; accN = 0;
    lines = 0; head = 0; align = 0;
    memset(pulseVotes, 0, sizeof(pulseVotes));
    memset(img, 0, sizeof(img));
  }
  void push(const int16_t *x, int n)
  {
    for(int i = 0; i < n; i++)
    {
      // Mix 1900 Hz to zero, smooth four samples, measure the phase step
      ph += 2 * (float)M_PI * 1900 / fs;
      if(ph > (float)M_PI) ph -= 2 * (float)M_PI;
      float r = x[i] * cosf(ph), q = -x[i] * sinf(ph);
      aRe += r - bRe[bPos]; aIm += q - bIm[bPos];
      bRe[bPos] = r; bIm[bPos] = q;
      bPos = (bPos + 1) & 3;
      float dRe = aRe * pRe + aIm * pIm, dIm = aIm * pRe - aRe * pIm;
      pRe = aRe; pIm = aIm;
      float hz = 1900 + atan2f(dIm, dRe) * fs / (2 * (float)M_PI);
      float v = (hz - 1500) / 800;
      acc += v < 0 ? 0 : v > 1 ? 1 : v;
      accN++;
      t += 1;
      int p = (int)(t * W / spl);
      if(p != px && p < W)
      {
        line[px] = (uint8_t)(acc / accN * 255);
        acc = 0; accN = 0; px = p;
      }
      if(t >= spl)
      {
        t -= spl;
        line[W - 1] = accN ? (uint8_t)(acc / accN * 255) : line[W - 2];
        acc = 0; accN = 0; px = 0;
        endLine();
      }
    }
  }
  const uint8_t *row(int back) const { return(img[(head - 1 - back + LINES) % LINES]); }
  int count() const { return(lines < LINES ? lines : LINES); }
  uint32_t total() const { return(lines); }

private:
  float fs = 6000, spl = 3000, ph = 0, pRe = 1, pIm = 0, t = 0;
  float bRe[4], bIm[4], aRe = 0, aIm = 0;
  int bPos = 0, px = 0, accN = 0;
  float acc = 0;
  uint8_t line[W];
  uint8_t img[LINES][W];
  uint32_t lines = 0;
  int head = 0, align = 0;
  uint16_t pulseVotes[W];

  void endLine()
  {
    // A phasing line: mostly black with one short white stretch (about 5 %
    // of the line). Its start, seen over several lines, is the line start.
    int white = 0, first = -1;
    for(int i = 0; i < W; i++) if(line[i] > 160) { if(first < 0) first = i; white++; }
    if(white >= W / 40 && white <= W / 8 && first >= 0)
    {
      pulseVotes[first]++;
      int best = 0;
      for(int i = 1; i < W; i++) if(pulseVotes[i] > pulseVotes[best]) best = i;
      if(pulseVotes[best] >= 5) align = best;
    }
    uint8_t *dst = img[head];
    for(int i = 0; i < W; i++) dst[i] = line[(i + align) % W];
    head = (head + 1) % LINES;
    lines++;
  }
};


//
// RESONIK R6: SSTV. A VIS code (300 ms of 1900 Hz, a 1200 Hz start bit, seven
// bits at 1100/1300 Hz, parity, stop) chooses the mode; then the picture is
// read line by line from the frequency of the sound (1500 Hz black, 2300 Hz
// white). Each line's 1200 Hz sync pulse is looked for near where it is due
// and the line start follows it, so a small difference in sample rate does
// not slant the picture. Martin M1 and M2, Scottie S1, S2 and DX, Robot 36.
// Pictures are 320 pixels wide, kept as RGB565.
//
class Sstv
{
public:
  static const int W = 320, HMAX = 256;
  struct Seg { float startMs, durMs; uint16_t px; uint8_t ch; };   // ch: 0 R, 1 G, 2 B, 3 Y, 4 chroma
  struct Mode { uint8_t vis; const char *name; float lineMs, syncAtMs, syncMs; uint16_t lines; uint8_t nseg; Seg seg[3]; float preMs; };
  static const Mode *modes(int *count)
  {
    static const Mode m[] =
    {
      { 44, "Martin M1", 446.446f, 0, 4.862f, 256, 3, { { 5.434f, 146.432f, 320, 1 }, { 152.438f, 146.432f, 320, 2 }, { 299.442f, 146.432f, 320, 0 } }, 0 },
      { 40, "Martin M2", 226.798f, 0, 4.862f, 256, 3, { { 5.434f, 73.216f, 320, 1 }, { 79.222f, 73.216f, 320, 2 }, { 153.010f, 73.216f, 320, 0 } }, 0 },
      { 60, "Scottie S1", 428.220f, 279.480f, 9.0f, 256, 3, { { 1.5f, 138.240f, 320, 1 }, { 141.240f, 138.240f, 320, 2 }, { 289.980f, 138.240f, 320, 0 } }, 9.0f },
      { 56, "Scottie S2", 277.692f, 179.128f, 9.0f, 256, 3, { { 1.5f, 88.064f, 320, 1 }, { 91.064f, 88.064f, 320, 2 }, { 189.628f, 88.064f, 320, 0 } }, 9.0f },
      { 76, "Scottie DX", 1050.300f, 693.6f, 9.0f, 256, 3, { { 1.5f, 345.600f, 320, 1 }, { 348.6f, 345.600f, 320, 2 }, { 703.2f, 345.600f, 320, 0 } }, 9.0f },
      { 8,  "Robot 36", 150.0f, 0, 9.0f, 240, 2, { { 12.0f, 88.0f, 320, 3 }, { 106.0f, 44.0f, 160, 4 } }, 0 },
    };
    *count = sizeof(m) / sizeof(m[0]);
    return(m);
  }

  // img must hold W * HMAX RGB565 pixels (PSRAM); fr is the frequency ring
  void begin(float fs, uint16_t *img, int16_t *fr, int frSize)
  {
    this->fs = fs; this->img = img; this->fr = fr; frN = frSize;
    ph = 0; pRe = 1; pIm = 0; bPos = 0;
    // Low-pass after mixing: Hamming-windowed sinc, 1000 Hz, NT taps. It
    // keeps the picture's 1100..2300 Hz (-800..+400 Hz after the mix) and
    // removes the mirror at 1800..3000 Hz that a short average lets through.
    for(int i = 0; i < NT; i++)
    {
      float m = i - (NT - 1) / 2.0f, x = 2 * 1000.0f / fs;
      float sinc = m == 0 ? x : sinf((float)M_PI * x * m) / ((float)M_PI * m);
      tap[i] = sinc * (0.54f - 0.46f * cosf(2 * (float)M_PI * i / (NT - 1)));
      bRe[i] = bIm[i] = 0;
    }
    n = 0; mode = nullptr; line = 0; done = false; state = HUNT;
    winAcc = 0; winN = 0; leaderWins = 0; lowWins = 0; misses = 0;
    lastLineDone = 0;
  }
  void push(const int16_t *x, int cnt)
  {
    for(int i = 0; i < cnt; i++) sample(x[i]);
  }
  const char *modeName() const { return(mode ? mode->name : ""); }
  int lines() const { return(line); }                 // Lines of the picture so far
  int height() const { return(mode ? mode->lines : HMAX); }
  bool receiving() const { return(state == IMAGE); }
  uint32_t finished() const { return(lastLineDone); }  // Changes when a line is done
  const uint16_t *row(int y) const { return(img + y * W); }
  void stop() { if(state == IMAGE) state = HUNT; }

private:
  enum { HUNT, VIS, IMAGE };   // and 3: reading the VIS bits
  static const int NT = 15;
  float fs = 6000, ph = 0, pRe = 1, pIm = 0, tap[NT], bRe[NT], bIm[NT];
  int bPos = 0, state = HUNT;
  uint16_t *img = nullptr;
  int16_t *fr = nullptr;
  int frN = 0;
  uint32_t n = 0;                // Samples seen
  const Mode *mode = nullptr;
  int line = 0;
  bool done = false;
  double lineStart = 0;          // Sample index where the current line starts
  double lineLen = 0;
  float winAcc = 0; int winN = 0, leaderWins = 0, lowWins = 0, misses = 0;
  uint32_t visEnd = 0;           // Sample index of the end of the start bit
  uint32_t lastLineDone = 0;
  int16_t chroma[W];             // Robot 36: the colour difference of the last even line

  float f(uint32_t k) const { return(fr[k % frN]); }

  float avg(double a, double b) const
  {
    uint32_t i0 = (uint32_t)a, i1 = (uint32_t)b;
    if(i1 <= i0) i1 = i0 + 1;
    float s = 0;
    for(uint32_t k = i0; k < i1; k++) s += f(k);
    return(s / (i1 - i0));
  }

  static uint8_t lum(float hz)
  {
    float v = (hz - 1500) * (255.0f / 800);
    return(v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v);
  }

  void sample(int16_t x)
  {
    // Frequency of the sound: mix 1900 Hz to zero, low-pass,
    // the phase step from one sample to the next
    ph += 2 * (float)M_PI * 1900 / fs;
    if(ph > (float)M_PI) ph -= 2 * (float)M_PI;
    bRe[bPos] = x * cosf(ph); bIm[bPos] = -x * sinf(ph);
    bPos = bPos == NT - 1 ? 0 : bPos + 1;
    float aRe = 0, aIm = 0;
    for(int i = 0, k = bPos; i < NT; i++, k = k == NT - 1 ? 0 : k + 1) { aRe += tap[i] * bRe[k]; aIm += tap[i] * bIm[k]; }
    float dRe = aRe * pRe + aIm * pIm, dIm = aIm * pRe - aRe * pIm;
    pRe = aRe; pIm = aIm;
    float hz = 1900 + atan2f(dIm, dRe) * fs / (2 * (float)M_PI);
    if(hz < 900) hz = 900;
    if(hz > 2600) hz = 2600;
    fr[n % frN] = (int16_t)hz;
    n++;

    if(state == IMAGE) { image(); return; }

    // 10 ms windows for the VIS code
    winAcc += hz; winN++;
    if(winN < (int)(fs * 0.010f)) return;
    float fw = winAcc / winN;
    winAcc = 0; winN = 0;
    if(state == HUNT)
    {
      // Leader: 1900 Hz windows; a window or two that straddle the 10 ms
      // break, or that noise spoils, do not end it
      if(fabsf(fw - 1900) < 150) { leaderWins++; lowWins = 0; misses = 0; return; }
      if(fabsf(fw - 1200) < 150 && leaderWins >= 15)
      {
        if(++lowWins < 2) return;
        // In the start bit: it began where the leader's 1900 Hz ended, the
        // point that best splits 15 ms of high from 15 ms of low before it
        uint32_t h = (uint32_t)(fs * 0.015f), best = n - h, lim = n - (uint32_t)(fs * 0.070f);
        float bestD = -1e9f;
        for(uint32_t t = n - h; t > lim; t--)
        {
          float d = avg(t - h, t) - avg(t, t + h);
          if(d > bestD) { bestD = d; best = t; }
        }
        visEnd = best + (uint32_t)(fs * 0.030f);
        state = 3;
        leaderWins = 0; lowWins = 0; misses = 0;
        return;
      }
      if(++misses > 2) { leaderWins = 0; lowWins = 0; misses = 0; }
      return;
    }
    if(state == 3 && n >= visEnd + (uint32_t)(fs * 0.270f))
    {
      // Seven data bits, LSB first, and even parity: 1100 Hz is 1
      // Noise pulls every reading toward the middle, so the threshold is
      // halfway between the lowest and the highest of the eight bits (or the
      // start bit's own reading when they are all alike)
      int code = 0, ones = 0;
      float v[8], lo = 1e9f, hi = -1e9f;
      for(int b = 0; b < 8; b++)
      {
        v[b] = avg(visEnd + fs * (0.030 * b + 0.006), visEnd + fs * (0.030 * b + 0.024));
        if(v[b] < lo) lo = v[b];
        if(v[b] > hi) hi = v[b];
      }
      float thr = hi - lo > 60 ? (hi + lo) / 2 : avg(visEnd - fs * 0.024, visEnd - fs * 0.006);
      for(int b = 0; b < 8; b++)
      {
        bool one = v[b] < thr;
        if(one) { ones++; if(b < 7) code |= 1 << b; }
      }
      int count;
      const Mode *m = modes(&count);
      mode = nullptr;
      if(!(ones & 1)) for(int k = 0; k < count; k++) if(m[k].vis == code) mode = &m[k];
      if(!mode) { state = HUNT; return; }
      // Picture starts after the stop bit (and, in Scottie, its first sync)
      lineLen = mode->lineMs * fs / 1000;
      lineStart = visEnd + fs * (0.270 + mode->preMs / 1000);
      line = 0;
      for(int i = 0; i < W * HMAX; i++) img[i] = 0;
      state = IMAGE;
    }
  }

  void image()
  {
    // A line is read once its last sample (and a little more) has arrived.
    // First its sync pulse is looked for near where it is due, and the line
    // start follows half the difference (the first lines follow it fully)
    if(n < lineStart + lineLen + fs * 0.012) return;
    double due = lineStart + mode->syncAtMs * fs / 1000;
    double sl = mode->syncMs * fs / 1000, win = fs * (line < 3 ? 0.008 : 0.003);
    double best = due; int bestCount = -1;
    for(double s = due - win; s <= due + win; s += 1)
    {
      int c = 0;
      for(uint32_t k = (uint32_t)s; k < (uint32_t)(s + sl); k++) if(f(k) < 1450) c++;
      if(c > bestCount) { bestCount = c; best = s; }
    }
    // Follow the sync: the line start by half the difference, and the line
    // length a little, so a sample rate that differs keeps the picture straight
    if(bestCount > sl * 0.5)
    {
      double d = best - due;
      lineStart += d * (line < 3 ? 1.0 : 0.5);
      if(line >= 3)
      {
        double nominal = mode->lineMs * fs / 1000;
        lineLen += d * 0.15;
        if(lineLen > nominal * 1.006) lineLen = nominal * 1.006;
        if(lineLen < nominal * 0.994) lineLen = nominal * 0.994;
      }
    }
    if(line < mode->lines && line < HMAX) readLine();
    line++;
    lastLineDone++;
    lineStart += lineLen;
    if(line >= mode->lines) state = HUNT;
  }

  void readLine()
  {
    uint16_t *dst = img + line * W;
    uint8_t rgb[3][W];
    bool robot = mode->vis == 8;
    for(int s = 0; s < mode->nseg; s++)
    {
      const Seg &g = mode->seg[s];
      double a = lineStart + g.startMs * fs / 1000, step = g.durMs * fs / 1000 / g.px;
      for(int p = 0; p < g.px; p++)
      {
        uint8_t v = lum(avg(a + p * step, a + (p + 1) * step));
        if(g.ch < 3) rgb[g.ch][p] = v;
        else if(g.ch == 3) rgb[0][p] = v;                        // Y
        else { chroma[p * 2] = chroma[p * 2 + 1] = v; }          // R-Y (even) or B-Y (odd)
      }
    }
    if(!robot)
    {
      for(int x = 0; x < W; x++) dst[x] = ((rgb[0][x] & 0xF8) << 8) | ((rgb[1][x] & 0xFC) << 3) | (rgb[2][x] >> 3);
      return;
    }
    // Robot 36: even lines carry R-Y, odd lines B-Y; each pair shares both
    static int16_t ry[W], by[W];
    int16_t *c = (line & 1) ? by : ry;
    for(int x = 0; x < W; x++) c[x] = chroma[x] - 128;
    for(int x = 0; x < W; x++)
    {
      float y = rgb[0][x], v = ry[x], u = by[x];
      int R = (int)(y + 1.402f * v), G = (int)(y - 0.344f * u - 0.714f * v), B = (int)(y + 1.772f * u);
      R = R < 0 ? 0 : R > 255 ? 255 : R; G = G < 0 ? 0 : G > 255 ? 255 : G; B = B < 0 ? 0 : B > 255 ? 255 : B;
      dst[x] = ((R & 0xF8) << 8) | ((G & 0xFC) << 3) | (B >> 3);
    }
  }
};

} // namespace Digi

#endif // DIGI_DECODERS_H
