// SPDX-License-Identifier: MIT
#include "d3d12_path_probe.h"
static HRESULT check(ID3D12Device *device)
{
    ComPtr<ID3D12RootSignature> root;
    return make_root(device, &root);
}
int main(int argc, char **argv) { return run_probe(argc, argv, "root", check); }
