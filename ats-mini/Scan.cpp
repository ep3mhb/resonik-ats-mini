#include "Common.h"
#include "Utils.h"
#include "Menu.h"

#define SCAN_POINTS      200 // Number of frequencies to scan

#define SCAN_OFF    0   // Scanner off, no data
#define SCAN_RUN    1   // Scanner running
#define SCAN_DONE   2   // Scanner done, valid data in scanData[]

struct ScanPoint
{
  uint8_t rssi;
  uint8_t snr;
};

static ScanPoint *scanData = nullptr;

static uint32_t scanTime = millis();
static uint32_t scanTuneStarted;
static uint8_t  scanStatus = SCAN_OFF;

static uint16_t scanPoints = SCAN_POINTS;   // R5: points of this sweep (Band View asks for fewer)
static uint32_t scanStartFreq; // Hz
static uint32_t scanStep;      // Hz
static uint16_t scanCount;
static uint8_t  scanBand = 255;   // r10 (#13): the band the last sweep was made on
static uint8_t  scanMinRSSI;
static uint8_t  scanMaxRSSI;
static uint8_t  scanMinSNR;
static uint8_t  scanMaxSNR;

static inline uint8_t min(uint8_t a, uint8_t b) { return(a<b? a:b); }
static inline uint8_t max(uint8_t a, uint8_t b) { return(a>b? a:b); }

float scanGetRSSI(uint32_t freq)
{
  // Input frequency must be in range of existing data
  if((scanStatus!=SCAN_DONE) || (freq<scanStartFreq) || ((freq-scanStartFreq)/scanStep>=scanCount))
    return(0.0);

  uint8_t result = scanData[(freq - scanStartFreq) / scanStep].rssi;
  return((result - scanMinRSSI) / (float)(scanMaxRSSI - scanMinRSSI + 1));
}

float scanGetSNR(uint32_t freq)
{
  // Input frequency must be in range of existing data
  if((scanStatus!=SCAN_DONE) || (freq<scanStartFreq) || ((freq-scanStartFreq)/scanStep>=scanCount))
    return(0.0);

  uint8_t result = scanData[(freq - scanStartFreq) / scanStep].snr;
  return((result - scanMinSNR) / (float)(scanMaxSNR - scanMinSNR + 1));
}

static void scanInit(uint32_t centerFreq, uint32_t step)
{
  scanStep    = step;
  scanCount   = 0;
  scanMinRSSI = 255;
  scanMaxRSSI = 0;
  scanMinSNR  = 255;
  scanMaxSNR  = 0;
  scanStatus  = SCAN_RUN;
  scanTime    = millis();
  scanBand    = bandIdx;

  const Band *band = getCurrentBand();
  int64_t freq = ((int64_t)(centerFreq / scanStep) - scanPoints / 2) * scanStep;
  int64_t span = (int64_t)scanStep * (scanPoints - 1);

  // Adjust to band boundaries
  if(freq + span > band->maximumFreq)
    freq = band->maximumFreq - span;
  if(freq < band->minimumFreq)
    freq = band->minimumFreq;
  scanStartFreq = freq;

  // Clear scan data
  memset(scanData, 0, SCAN_POINTS * sizeof(*scanData));

  // A preceding confirmed tune has acknowledged STC. Start our own tune
  // before waiting for completion, even if already at the first frequency.
  scanTuneStarted = millis();
  rx.setFrequency(freqFromHz(scanStartFreq, currentMode));
}

// RESONIK R5: abortable = false for the Band View page, which sweeps from
// the main loop. consumeAbortPending() is for blocking scans: it takes the
// knob's button (and waits for its release) and the remote commands for
// itself, so on the Band View page no click or press ever reached the page
// and it could not be left: the radio looked hung (Mohammad, 21 Nov).
static bool scanTickTime(bool abortable = true)
{
  // Scan must be on
  if((scanStatus!=SCAN_RUN) || (scanCount>=scanPoints)) return(false);

  if(abortable && consumeAbortPending())
  {
    scanStatus = SCAN_DONE;
    return(false);
  }

  // Wait for the right time
  if(millis() - scanTime < TUNE_POLL_INTERVAL_MS) return(true);

  // This is our current frequency to scan
  uint32_t freq = scanStartFreq + scanStep * scanCount;

  // Poll for the tuning status. The deadline counts only while the tune is
  // not complete: from the main loop a pass can take longer than the
  // deadline (a screen redraw, the web page), with the tune long done.
  if(!rx.pollTuneStatus())
  {
    if(millis() - scanTuneStarted >= TUNE_TIMEOUT_MS)
    {
      scanStatus = SCAN_DONE;
      return(false);
    }
    scanTime = millis();
    return(true);
  }

  // Do not attach measurements to a stale or unexpected frequency.
  if(rx.getCurrentFrequency() != freqFromHz(freq, currentMode))
  {
    scanStatus = SCAN_DONE;
    return(false);
  }

  // Measure RSSI/SNR values
  rx.getCurrentReceivedSignalQuality();
  scanData[scanCount].rssi = rx.getCurrentRSSI();
  scanData[scanCount].snr  = rx.getCurrentSNR();

  // Measure range of values
  scanMinRSSI = min(scanData[scanCount].rssi, scanMinRSSI);
  scanMaxRSSI = max(scanData[scanCount].rssi, scanMaxRSSI);
  scanMinSNR  = min(scanData[scanCount].snr, scanMinSNR);
  scanMaxSNR  = max(scanData[scanCount].snr, scanMaxSNR);

  // Next frequency to scan
  freq += scanStep;

  // Set next frequency to scan or expire scan
  if((++scanCount >= scanPoints) || !isFreqInBand(getCurrentBand(), freq) || (abortable && consumeAbortPending()))
    scanStatus = SCAN_DONE;
  else
  {
    scanTuneStarted = millis();
    rx.setFrequency(freqFromHz(freq, currentMode));
  }

  // Save last scan time
  scanTime = millis() - TUNE_POLL_INTERVAL_MS;

  // Return current scan status
  return(scanStatus==SCAN_RUN);
}

// r10 (GitHub #13): true when the last full sweep (from the Scan menu, not
// Band View's shorter one) was made on this band with this step and covers
// freq, so the Scan menu can show it again without scanning
bool scanHasSweep(uint32_t freq, uint32_t step)
{
  if(!scanData || scanStatus != SCAN_DONE || scanPoints != SCAN_POINTS) return(false);
  if(scanBand != bandIdx || step != scanStep || !scanCount) return(false);
  return(freq >= scanStartFreq && (freq - scanStartFreq) / scanStep < scanCount);
}

//
// Run entire scan once
//
void scanRun(uint32_t centerFreq, uint32_t step)
{
  // Allocate once and retain the samples for drawing after the scan.
  if(!scanData)
  {
    scanData = static_cast<ScanPoint *>(ps_malloc(SCAN_POINTS * sizeof(*scanData)));
    if(!scanData)
      return;
  }

  // Mute the audio
  muteOn(MUTE_TEMP, true);
  // Flag is set by rotary encoder and cleared on seek/scan entry
  seekStop = false;
  // Save current frequency
  uint32_t curFreq = currentFrequency;
  // Scan receiver frequencies without the SSB tuning or calibration offset.
  if(isSSB()) rx.setSSBBfo(0);
  // Scan the whole range
  scanPoints = SCAN_POINTS;
  for(scanInit(centerFreq, step) ; scanTickTime();) delay(1);
  // Restore current frequency
  if(isSSB()) rx.setFrequencyConfirmed(getReceiverFrequency(curFreq));
  // Restore the derived BFO and calibration before unmuting.
  updateFrequency(curFreq, false);
  // Unmute the audio
  muteOn(MUTE_TEMP, false);
}

//
// RESONIK R5: the same sweep, step by step, for the Band View page, and the
// peaks of the last sweep for Auto-Store
//
static uint32_t asyncFreq = 0;

bool scanAsyncStart(uint32_t centerFreq, uint32_t step, int points)
{
  if(!scanData)
  {
    scanData = static_cast<ScanPoint *>(ps_malloc(SCAN_POINTS * sizeof(*scanData)));
    if(!scanData) return(false);
  }
  if(!asyncFreq)
  {
    asyncFreq = currentFrequency;
    muteOn(MUTE_TEMP, true);
    if(isSSB()) rx.setSSBBfo(0);
    // The library waits 30 ms after every tune before it returns; the tune
    // itself is then asked about until it is complete. Here the wait is
    // 8 ms: it was a third or more of the time of every point of the sweep
    // (Mohammad, 21 Nov: Band View very slow). Not with the automatic
    // antenna capacitor on MW and LW, which early questions disturb.
    const Band *band = getCurrentBand();
    bool automatic = autoAntennaCapacitor && (band->bandType == MW_BAND_TYPE || band->bandType == LW_BAND_TYPE);
    rx.setMaxDelaySetFrequency(automatic ? MAX_DELAY_AFTER_SET_FREQUENCY : 8);
  }
  seekStop = false;
  scanPoints = points < 10 ? 10 : points > SCAN_POINTS ? SCAN_POINTS : points;
  scanInit(centerFreq, step);
  return(true);
}

// One step; false when the sweep is complete
bool scanAsyncTick()
{
  return(scanTickTime(false));
}

void scanAsyncStop()
{
  if(!asyncFreq) return;
  scanStatus = SCAN_DONE;
  rx.setMaxDelaySetFrequency(MAX_DELAY_AFTER_SET_FREQUENCY);
  if(isSSB()) rx.setFrequencyConfirmed(getReceiverFrequency(asyncFreq));
  updateFrequency(asyncFreq, false);
  muteOn(MUTE_TEMP, false);
  asyncFreq = 0;
}

// The last sweep: start, step, points and the RSSI of each (dBuV)
int scanLastSweep(uint32_t *start, uint32_t *step, uint8_t *rssiOut, int max)
{
  if(!scanData || scanStatus == SCAN_OFF) return(0);
  int n = scanCount < max ? scanCount : max;
  for(int i = 0; i < n; i++) rssiOut[i] = scanData[i].rssi;
  *start = scanStartFreq;
  *step = scanStep;
  return(n);
}

// Strongest peaks of the last sweep, at least 10 dB over its median
int scanPeaks(uint32_t *freqs, int max)
{
  if(!scanData || scanStatus != SCAN_DONE || scanCount < 5) return(0);
  uint8_t sorted[SCAN_POINTS];
  for(int i = 0; i < scanCount; i++) sorted[i] = scanData[i].rssi;
  for(int i = 1; i < scanCount; i++) for(int j = i; j > 0 && sorted[j] < sorted[j - 1]; j--) { uint8_t t = sorted[j]; sorted[j] = sorted[j - 1]; sorted[j - 1] = t; }
  int floorRssi = sorted[scanCount / 2];
  int idx[SCAN_POINTS], n = 0;
  for(int i = 1; i < scanCount - 1; i++)
  {
    int r = scanData[i].rssi;
    if(r >= floorRssi + 10 && r >= scanData[i - 1].rssi && r > scanData[i + 1].rssi) idx[n++] = i;
  }
  // Strongest first
  for(int i = 1; i < n; i++) for(int j = i; j > 0 && scanData[idx[j]].rssi > scanData[idx[j - 1]].rssi; j--) { int t = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = t; }
  if(n > max) n = max;
  for(int i = 0; i < n; i++) freqs[i] = scanStartFreq + scanStep * idx[i];
  return(n);
}

//
// Upstream v2.47 (FM-DX protocol): a blocking sweep with a callback per point
//
// Tune and sample one point, yielding while waiting for completion.
static bool scanMeasure(uint32_t freq, uint8_t& rssi, uint8_t& snr)
{
  if(consumeAbortPending()) return(false);
  const uint32_t started = millis();
  uint32_t lastPoll = started;
  const uint16_t target = freqFromHz(freq, currentMode);
  rx.setFrequency(target);

  for(;;)
  {
    if(consumeAbortPending() || millis() - started >= TUNE_TIMEOUT_MS) return(false);
    if(millis() - lastPoll >= TUNE_POLL_INTERVAL_MS)
    {
      lastPoll = millis();
      if(rx.pollTuneStatus()) break;
    }
    delay(1);
  }

  // Do not attach measurements to a stale or unexpected frequency.
  if(rx.getCurrentFrequency() != target) return(false);
  rx.getCurrentReceivedSignalQuality();
  rssi = rx.getCurrentRSSI();
  snr = rx.getCurrentSNR();
  return(true);
}

bool scanSweep(uint32_t from, uint32_t to, uint32_t step, ScanSample sample, void *context)
{
  const Band *band = getCurrentBand();
  if(!step || !sample || from > to ||
     !isFreqInBand(band, from) || !isFreqInBand(band, to)) return(false);

  for(uint32_t freq = from;; freq += step)
  {
    uint8_t rssi, snr;
    if(!scanMeasure(freq, rssi, snr)) return(false);
    if(!sample(freqToHz(freqFromHz(freq, currentMode), currentMode), rssi, snr, context)) return(false);
    // Subtraction avoids overflow and allows an end not aligned to the step.
    if(to - freq < step) return(true);
    delay(1);
  }
}
