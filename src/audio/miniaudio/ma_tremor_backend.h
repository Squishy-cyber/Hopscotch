#ifndef BS_MA_TREMOR_BACKEND_H
#define BS_MA_TREMOR_BACKEND_H

#include "miniaudio.h"

/* Keep every direct decoder and resource-manager decoder on the same codec
 * policy. The built-in backends remain available if Tremor rejects a stream. */
ma_decoder_config bsAudioDecoderConfig(void);
void bsAudioConfigureResourceManager(ma_resource_manager_config *config);

#if defined(BS_AUDIO_TREMOR)
extern ma_decoding_backend_vtable bsTremorBackendVTable;
#endif

#endif
