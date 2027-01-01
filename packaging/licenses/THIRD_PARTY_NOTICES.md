# Third-party notices

ForeverTAS portable bundles dynamically deploy the Qt runtime components used
by the application. Qt is available under the GNU Lesser General Public License
version 3; the complete license text and Qt GPL exception are included beside
this notice. Corresponding Qt source code is available from
https://download.qt.io/official_releases/qt/.

ForeverTAS embeds ForeverValidator. Its license is installed as
`ForeverValidator-LICENSE.txt` in every bundle.

ForeverTAS embeds the WebAssembly Micro Runtime (WAMR) 2.4.6 from the Bytecode
Alliance (https://github.com/bytecodealliance/wasm-micro-runtime), which runs
voice understanding modules. It is available under the Apache License 2.0 with
LLVM exception; its license is installed as `WAMR-LICENSE.txt`. ForeverTAS
modified one file of it (`third_party/wamr/FOREVERTAS-PATCH.diff` in the
ForeverTAS source).

The AMD HIP Linux AppImage bundles the HIP runtime, ROCr HSA runtime,
rocprofiler-register, and libdrm-amdgpu. Their license notices are included
beside this file in that bundle.

Builds with the In-game render mode (releases, and source builds unless it is
turned off) also ship the libraries it uses; their licenses are in the
`render-module` folder beside this file.

Voice control uses mse, ForeverTAS's own speech engine; its notices (and the
MinGW-w64 runtime licence of the Windows build) are in the `voice` folder beside
this file. The Moonshine English speech model it runs is not part of the
release: it is downloaded from download.moonshine.ai only after you agree to it,
and its MIT licence is in the same folder.

Additional system libraries collected into a Linux AppImage retain their own
licenses. Release builders must inspect the generated AppDir and include any
notices required by those libraries before publishing a release.

ForeverTAS includes Monocypher 4.0.2 (https://monocypher.org) to check the
signature of the voice module index. Monocypher is dual-licensed under the
2-clause BSD licence and CC0; its licence is installed as
`Monocypher-LICENCE.md`.
