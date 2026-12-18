# CoD4x Client
<p align="center">
  <img src="assets/github/banner.png?raw=true" />
</p>

A [CoD4x Server](https://github.com/callofduty4x/CoD4x_Server)-compatible client.

This client version isn't compatible with CoD4x servers that require client authentication, however, it is compatible with servers that have client authentication disabled (`sv_noauth 1`).

Modifications of this client **may** end up in the official release, so merge requests are very welcome.

# Build:

## Build prerequisites:
 - [CMake](https://cmake.org/)
 - [MinGW](http://www.mingw.org/)
 - [NASM](http://www.nasm.us/)

Make sure you've got the necessary binaries in the system `$PATH` environment variable. [Click here to learn more.](https://superuser.com/questions/284342/what-are-path-and-other-environment-variables-and-how-can-i-set-or-use-them)

## Building on Windows:
```shell
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=i686-w64-mingw32-gcc -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ -G "MinGW Makefiles"
cmake --build build --parallel
```

## Cross-compiling on Linux:
```shell
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=i686-w64-mingw32-gcc -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++
cmake --build build --parallel
```

---

After a successful build, the build artifact is located in `build/bin/cod4x_021.dll`.

## Volumetric smoke

The client embeds the renderer, shaders and noise texture in `cod4x_021.dll`. No map bake, mod download or separate smoke DLL is required. The server selects the appearance. Add **one** of these lines to the server config before loading a map.

```cfg
sets sv_volumetricSmoke "v1"                                  // Original
sets sv_volumetricSmoke "v1 style=1 edge_softness=0.6"        // Rising Wisps with softer edges
```

With no selection the client keeps stock smoke. For mods that publish `smoke_type`, `0` forces stock and `1` selects volumetric smoke with the supplied settings or the defaults. The client enables `r_zFeather` while volumetric smoke is active to obtain scene depth. Clients without this feature still show stock smoke.

Use `r_volumetricSmokeQuality half` (default), `quarter` or `full` for local rendering resolution. Run `volumetricsmoke_status` while connected to check the selected style, renderer readiness and active cloud count.

The server can append settings such as `radius=255 height=224 bloom_time=2.5 duration=11.5 fade_time=2` to the v1 line. Times are in seconds. See [policy.hpp](src/v_smoke/policy.hpp) for ranges. The renderer clips against scene depth, but the cloud can extend through walls and does not react to bullets.

Each grenade builds a 32 x 32 x 32 density volume at 64 ticks per second during bloom and fade. The map's existing light grid supplies colour, and a smaller volume caches self-shadowing. Server settings include `thicken=0.5` (seconds), `shadow_strength=0.8` and `lightgrid_strength=0.55` (both range from 0 to 1).

Smoke draws before the emissive pass and writes depth for the opaque core. This lets depth-tested effects draw in front of the cloud while hiding those behind it. The translucent fringe does not progressively dim particles.

When porting to another client, check the stock 1.7 hook sites in [cl_smoke.c](src/cl_smoke.c). If you edit [smoke.hlsl](src/v_smoke/smoke.hlsl), rebuild the embedded shader pack using the commands in [smoke_shaders.cpp](tools/smoke_shaders.cpp).

## License:
The following conditions apply: https://support.activision.com/license

THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
