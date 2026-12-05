#ifndef PATCHES_H
#define PATCHES_H

#include <FS.h>
#include "PatchParser.h"

#define PATCH_SET_COUNT 3

enum PatchMode : uint8_t { PATCH_AM, PATCH_SSB, PATCH_MODE_COUNT };
extern const char *const patchModeNames[PATCH_MODE_COUNT];
extern const char *const patchSetNames[PATCH_SET_COUNT + 1];
// RESONIK R7: user name of a patch set (up to PATCH_NAME_MAX characters);
// "Default" and "Custom N" when no name is set
#define PATCH_NAME_MAX 7
const char *patchSetName(uint8_t slot);
bool patchesRename(uint8_t slot, const String &name, const char *&error);

void patchesInit();
bool patchesTick();
void patchesSnapshot(uint8_t &selected, bool &busy);
uint8_t patchesModes(uint8_t slot);
// Apply and save a selection on the main task.
bool patchesSelect(uint8_t slot);
bool loadDSPPatch(uint8_t bandwidth, bool draw = true);
bool dspPatchLoaded();
// RESONIK R7: true when an uploaded (not Default) SSB patch is in the chip
bool dspCustomSsbPatch();
// RESONIK R7: decoders (FT8/FT4, CW, Digital, SSTV, CW strip) need the
// Default patch; on = a decoder is running, off = back to the chosen set
void patchesDecoderDefault(bool on, bool reload = true);
void patchesEnsure();
// R7: true when the patch for this mode (AM/SSB) is not the one in the chip
bool dspPatchNeedsLoad(uint8_t mode);
bool patchesDelete(uint8_t slot, const char *&error);
bool patchesRequestSelection(uint8_t slot, const char *&error);

// Owned by one HTTP request; destruction cleans up an interrupted upload.
struct PatchUpload
{
  PatchUpload() = default;
  ~PatchUpload() { cancel(); }
  PatchUpload(const PatchUpload &) = delete;
  PatchUpload &operator=(const PatchUpload &) = delete;

  const char *error = nullptr;
  void begin(uint8_t slot, PatchMode mode);
  void write(size_t index, const uint8_t *data, size_t len, bool final);
  void finish();

private:
  void cancel();
  // Receiving and Ready both hold the storage reservation.
  enum class State : uint8_t { Idle, Receiving, Ready };
  State state = State::Idle;
  uint8_t slot = 0;
  PatchMode mode = PATCH_AM;
  File file;
  PatchStream parser;
  size_t received = 0;
};

#endif
