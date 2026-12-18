// Rebuild on Windows from the repository root:
// g++ -std=c++17 tools/smoke_shaders.cpp -ld3dcompiler -o build/smoke_shaders.exe
// build/smoke_shaders.exe
#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <fstream>
#include <sstream>

int main()
{
    std::ostringstream bytes(std::ios::binary | std::ios::out);
    for (const char *style : {"0", "1"})
    {
        const D3D_SHADER_MACRO macros[] = {{"SMOKE_RISING_WISPS", style}, {nullptr, nullptr}};
        for (const char *entry : {"full", "reduced_pass", "composite", "particle_depth"})
        {
            Microsoft::WRL::ComPtr<ID3DBlob> code, error;
            if (FAILED(D3DCompileFromFile(L"src/v_smoke/smoke.hlsl", macros, nullptr, entry, "ps_3_0",
                                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &error)))
            {
                fprintf(stderr, "%s: %s\n", entry, error ? (const char*)error->GetBufferPointer() : "compile failed");
                return 1;
            }
            const DWORD size = DWORD(code->GetBufferSize());
            bytes.write(reinterpret_cast<const char*>(&size), sizeof(size));
            bytes.write(static_cast<const char*>(code->GetBufferPointer()), size);
        }
    }
    std::ofstream out("src/v_smoke/smoke.shaders", std::ios::binary);
    out << bytes.str();
    return out ? 0 : 1;
}
