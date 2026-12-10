/* Predefined D3DSBT_ALL for non-pure devices. Device-owned allocations,
 * resource lists and render targets are outside a D3D9 state block. */
#define D3D9_CAPTURED_FIELDS(F) \
    F(states) F(viewport) F(z_range) F(scissor) F(scissor_test) F(stage) F(extra_stage) \
    F(second_stage_operation) F(texture) F(extra_textures) F(world) F(view) F(projection) \
    F(material) F(decl) F(vertex_shader) F(pixel_shader) F(vs_constants) \
    F(ps_constants) F(int_constants) F(bool_constants) F(stream) F(stream_offset) \
    F(stream_stride) F(extra_streams) F(frequency) F(index_buffer) F(index_size)

typedef struct osvgpu_d3d9_block {
    struct osvgpu_d3d9_block *next;
    __typeof__(((osvgpu_d3d9_device *)0)->lights) lights;
#define D3D9_FIELD(name) __typeof__(((osvgpu_d3d9_device *)0)->name) name;
    D3D9_CAPTURED_FIELDS(D3D9_FIELD)
#undef D3D9_FIELD
} osvgpu_d3d9_block;

enum { D9_BLOCK_DELETE=2, D9_BLOCK_EXECUTE=3, D9_BLOCK_CAPTURE=4, D9_BLOCK_CREATE=5 };

static HRESULT APIENTRY state_set(HANDLE handle, D3DDDIARG_STATESET *args)
{
    osvgpu_d3d9_device *dev=handle;
    if (!dev || !args) return E_INVALIDARG;
    osvgpu_d3d9_block **slot=&dev->blocks;
    if (args->Operation==D9_BLOCK_CREATE) {
        if (args->StateBlockType!=D3DSBT_ALL) return D3DERR_NOTAVAILABLE;
        osvgpu_d3d9_block *block=HeapAlloc(GetProcessHeap(),0,sizeof(*block));
        if (!block) return E_OUTOFMEMORY;
        block->next=*slot;
        *slot=block;
        args->hStateSet=block;
        memcpy(block->lights,dev->lights,sizeof(block->lights));
    } else {
        if (args->Operation!=D9_BLOCK_DELETE && args->Operation!=D9_BLOCK_CAPTURE &&
            args->Operation!=D9_BLOCK_EXECUTE) return D3DERR_NOTAVAILABLE;
        while (*slot && *slot!=args->hStateSet) slot=&(*slot)->next;
        if (!*slot) return E_INVALIDARG;
    }
    osvgpu_d3d9_block *block=*slot;
    switch (args->Operation) {
    case D9_BLOCK_DELETE:
        *slot=block->next;
        HeapFree(GetProcessHeap(),0,block);
        break;
    case D9_BLOCK_EXECUTE:
#define D3D9_RESTORE(name) memcpy(&dev->name,&block->name,sizeof(block->name));
        D3D9_CAPTURED_FIELDS(D3D9_RESTORE)
#undef D3D9_RESTORE
        for (UINT i=0;i<ARRAYSIZE(block->lights);++i)
            if (block->lights[i].live && dev->lights[i].live) dev->lights[i]=block->lights[i];
        for (UINT i=0;i<ARRAYSIZE(dev->extra_streams);++i) dev->extra_streams[i].user=NULL;
        dev->user_stream=NULL;
        dev->user_indices=NULL;
        ++dev->shader_generation[0];
        ++dev->shader_generation[1];
        break;
    default:
#define D3D9_SAVE(name) memcpy(&block->name,&dev->name,sizeof(block->name));
        D3D9_CAPTURED_FIELDS(D3D9_SAVE)
#undef D3D9_SAVE
        for (UINT i=0;i<ARRAYSIZE(block->lights);++i)
            if (block->lights[i].live) block->lights[i]=dev->lights[i];
        break;
    }
    return S_OK;
}
#undef D3D9_CAPTURED_FIELDS

static void forget_block_binding(osvgpu_d3d9_device *dev,const void *object)
{
    for (osvgpu_d3d9_block *b=dev->blocks;b;b=b->next) {
        if (b->texture==object) b->texture=NULL;
        for (UINT i=0;i<ARRAYSIZE(b->extra_textures);++i)
            if (b->extra_textures[i]==object) b->extra_textures[i]=NULL;
        for (UINT i=0;i<ARRAYSIZE(b->extra_streams);++i)
            if (b->extra_streams[i].buffer==object) b->extra_streams[i].buffer=NULL;
        if (b->stream==object) b->stream=NULL;
        if (b->index_buffer==object) b->index_buffer=NULL;
        if (b->decl==object) b->decl=NULL;
        if (b->vertex_shader==object) b->vertex_shader=NULL;
        if (b->pixel_shader==object) b->pixel_shader=NULL;
    }
}
