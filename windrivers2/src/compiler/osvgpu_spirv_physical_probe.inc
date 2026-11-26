/* MIT. Bounded first-stage physical-store recognizer. This stage never
 * produces code or runtime metadata; callers must reject until lowering exists. */
static bool
osvgpu_physical_store_probe(const uint32_t *code, size_t count, const char *entry)
{
    if (!code || count < 5 || !entry || strcmp(entry, "main") ||
        code[0] != 0x07230203 || code[1] != 0x00010300 ||
        !code[3] || code[3] > SPV_MAX_IDS || code[4]) return false;
    const uint32_t *p = code + 5, *end = code + count, *q;
    bool ids[SPV_MAX_IDS] = {0};
#define TAKE(op,n) ((size_t)(end-p) >= (n) && p[0] == (((n)<<16)|(op)) ? (q=p, p+=(n), q) : NULL)
#define NEED(x) do { if (!(x)) return false; } while (0)
#define ID(x) ((x) && (x) < code[3] && !ids[x] && (ids[x] = true))
    NEED((q=TAKE(17,2)) && q[1]==1);
    NEED((q=TAKE(17,2)) && q[1]==11);
    NEED((q=TAKE(17,2)) && q[1]==5347);
    static const uint32_t ext[] = {1599492179,1599227979,1937336432,1818321769,1869902687,1701273970,1718968927,7497062};
    NEED((q=TAKE(10,9)) && !memcmp(q+1,ext,sizeof(ext)));
    NEED((q=TAKE(14,3)) && q[1]==5348 && q[2]==1);
    NEED((q=TAKE(15,5)) && q[1]==5 && q[3]==1852399981 && q[4]==0);
    uint32_t main_id=q[2];
    NEED((q=TAKE(16,6)) && q[1]==main_id && q[2]==17 && q[3]==1 && q[4]==1 && q[5]==1);
    NEED((q=TAKE(71,3)) && q[1] && q[2]==2); uint32_t push=q[1];
    NEED((q=TAKE(72,5)) && q[1]==push && q[2]==0 && q[3]==35 && q[4]==0);
    NEED((q=TAKE(71,3)) && q[1] && q[2]==2); uint32_t output=q[1];
    NEED((q=TAKE(72,5)) && q[1]==output && q[2]==0 && q[3]==35 && q[4]==0);
    NEED((q=TAKE(19,2)) && ID(q[1])); uint32_t vt=q[1];
    NEED((q=TAKE(33,3)) && ID(q[1]) && q[2]==vt); uint32_t ft=q[1];
    NEED((q=TAKE(21,4)) && ID(q[1]) && q[2]==32 && q[3]==0); uint32_t u32=q[1];
    NEED((q=TAKE(21,4)) && ID(q[1]) && q[2]==64 && q[3]==0); uint32_t u64=q[1];
    NEED((q=TAKE(30,3)) && q[1]==push && ID(q[1]) && q[2]==u64);
    NEED((q=TAKE(30,3)) && q[1]==output && ID(q[1]) && q[2]==u32);
    NEED((q=TAKE(32,4)) && ID(q[1]) && q[2]==9 && q[3]==push); uint32_t pp=q[1];
    NEED((q=TAKE(32,4)) && ID(q[1]) && q[2]==9 && q[3]==u64); uint32_t pu=q[1];
    NEED((q=TAKE(32,4)) && ID(q[1]) && q[2]==5349 && q[3]==output); uint32_t op=q[1];
    NEED((q=TAKE(32,4)) && ID(q[1]) && q[2]==5349 && q[3]==u32); uint32_t ou=q[1];
    NEED((q=TAKE(59,4)) && q[1]==pp && ID(q[2]) && q[3]==9); uint32_t pc=q[2];
    NEED((q=TAKE(43,4)) && q[1]==u32 && ID(q[2]) && q[3]==0); uint32_t zero=q[2];
    NEED((q=TAKE(43,4)) && q[1]==u32 && ID(q[2])); uint32_t value=q[2];
    NEED((q=TAKE(54,5)) && q[1]==vt && q[2]==main_id && ID(q[2]) && !q[3] && q[4]==ft);
    NEED((q=TAKE(248,2)) && ID(q[1]));
    NEED((q=TAKE(65,5)) && q[1]==pu && ID(q[2]) && q[3]==pc && q[4]==zero); uint32_t member=q[2];
    NEED((q=TAKE(61,4)) && q[1]==u64 && ID(q[2]) && q[3]==member); uint32_t address=q[2];
    NEED((q=TAKE(120,4)) && q[1]==op && ID(q[2]) && q[3]==address); uint32_t base=q[2];
    NEED((q=TAKE(65,5)) && q[1]==ou && ID(q[2]) && q[3]==base && q[4]==zero); uint32_t dest=q[2];
    NEED((q=TAKE(62,5)) && q[1]==dest && q[2]==value && q[3]==2 && q[4]==4);
    NEED(TAKE(253,1) && TAKE(56,1) && p==end);
#undef ID
#undef NEED
#undef TAKE
    return true;
}
