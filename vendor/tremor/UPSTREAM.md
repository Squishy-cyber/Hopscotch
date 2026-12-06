Xiph.Org Tremor (fixed-point Ogg Vorbis decoder)

Source: https://gitlab.xiph.org/xiph/tremor.git
Commit: 820fb3237ea81af44c9cc468c8b4e20128e3e5ad
License: BSD-3-Clause; see COPYING.

Codec sources are unmodified. CMake builds them statically, using the existing
libogg dependency. ARM builds use Tremor's ARM integer multiply assembly in ARM
mode, with full precision (no _LOW_ACCURACY_). Signed wrapping is enabled for
the codec's fixed-point arithmetic; strict aliasing and fast math are disabled.
The adapter is src/audio/miniaudio/ma_tremor_backend.c.
