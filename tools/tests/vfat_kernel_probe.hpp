// Included only in a dedicated QEMU test build, never in the normal kernel.
extern "C" int32_t sys_writefile(const int8_t*,const uint8_t*,uint32_t,int32_t);
extern "C" int32_t sys_readfile(const int8_t*,uint8_t*,uint32_t);

extern "C" int32_t sys_rename(const int8_t*,const int8_t*);
extern "C" int32_t sys_remove(const int8_t*);

static void RunVfatReadTest(kos::fs::Filesystem& fs) {
    uint8_t legacy[8];
    if (fs.ReadFile("/FAT16.TXT",legacy,sizeof(legacy)) == 3 && legacy[0] == 'O') {
        unsigned seen = 0;
        const int32_t count = fs.EnumDirV2("/", [](const kos::fs::DirEntryV2* e, void* raw) {
            if (!e->hasLongName && kos::fs::vfat::Equal(e->shortName,"FAT16.TXT",9) && e->size == 3)
                ++*static_cast<unsigned*>(raw);
            return true;
        }, &seen);
        kos::console::Logger::Log(count > 0 && seen == 1 ? "vfat-fat16: PASS" : "vfat-fat16: FAIL");
        return;
    }
    auto content = [&](const char* path) {
        uint8_t bytes[8];
        if (fs.ReadFile(path,bytes,sizeof(bytes)) != 8) return false;
        const char* text = "LFN PASS";
        for (unsigned j=0;j<8;++j) if (bytes[j] != uint8_t(text[j])) return false;
        return true;
    };
    const char* path = "/Documentos de prueba/Copia de trabajo/Texto de edición.txt";
    const char* alias = "/DOCUME~1/COPIAD~1/TEXTOD~1.TXT";
    unsigned seen = 0;
    uint8_t bytes[8];
    uint32_t size = 0;
    const auto pass = [&](const char* name, bool ok) {
        kos::console::Logger::LogKV(name,ok ? "pass" : "FAIL");
        return ok;
    };
    bool ok = true;
    ok &= pass("vfat lookup long", content(path));
    ok &= pass("vfat lookup alias", content(alias));
    ok &= pass("vfat lookup case", content("/DOCUMENTOS DE PRUEBA/COPIA DE TRABAJO/TEXTO DE EDICIÓN.TXT"));
    const auto count = fs.EnumDirV2("/Documentos de prueba/Copia de trabajo", [](const kos::fs::DirEntryV2* e,void* raw) {
        using kos::fs::vfat::Equal;
        const char* full = "Texto de edición.txt";
        if (e->hasLongName && e->size == 8 && !e->isDir &&
            Equal(e->name,full,sizeof("Texto de edición.txt")-1) &&
            Equal(e->shortName,"TEXTOD~1.TXT",12)) ++*static_cast<unsigned*>(raw);
        return true;
    }, &seen);
    ok &= pass("vfat directory entries", count == 15 && seen == 1);
    ok &= pass("vfat partial read", fs.ReadAt(path,4,bytes,4,&size) == 4 && size == 8 && bytes[0] == 'P');
    ok &= pass("vfat short regression", fs.ReadFile("/PLAIN.TXT",bytes,sizeof(bytes)) == 3 && bytes[0] == 'O');
    ok &= pass("vfat no truncation", fs.ReadFile("/Documentos de prueba/Copia de trabajo/TEXTO-extra.TXT",bytes,sizeof(bytes)) < 0);
    ok &= pass("vfat directory type", !fs.DirExists(path));
    ok &= pass("vfat alias retains content", content(alias));
    uint8_t marker;
    if (fs.ReadFile("/REMTST.FLG",&marker,1)==1) {
        bool ok=content(path) &&
            fs.ReadFile("/Escritura de prueba/Sección de prueba/PIEZA movida.txt",bytes,sizeof(bytes))==8 &&
            bytes[5]=='M' &&
            fs.ReadFile("/ROLLBACK/PIEZAD~1.TXT",bytes,sizeof(bytes))<0 &&
            fs.ReadFile("/ROLLBACK/PIEZAD~2.TXT",bytes,sizeof(bytes))<0 &&
            !fs.DirExists("/ROLLBACK/Carpeta renovada");
        kos::console::Logger::Log(ok ? "vfat-remount: PASS" : "vfat-remount: FAIL");
    }

    if (fs.ReadFile("/WRITETST.FLG",&marker,1)==1) {
        constexpr char target[]="/Escritura de prueba/Sección de prueba/Escrito desde API.txt";
        static constexpr uint8_t proof[]={'A','P','I','-','O','K','\n'};
        const bool passed=sys_writefile(target,nullptr,0,0)==0 &&
            sys_writefile(target,proof,sizeof(proof),1)==sizeof(proof) &&
            sys_readfile(target,bytes,sizeof(bytes))==sizeof(proof) &&
            bytes[0]=='A' && bytes[4]=='O';
        pass("vfat-create syscall",passed);
        constexpr char newer[]="/Escritura de prueba/Sección de prueba/Renombrado API.txt";
        bool mutations=passed && sys_rename(target,newer)==0 &&
            sys_readfile(target,bytes,sizeof(bytes))<0 &&
            sys_readfile(newer,bytes,sizeof(bytes))==sizeof(proof) &&
            sys_remove("/Escritura de prueba/Sección de prueba/.")<0 &&
            sys_remove(newer)==0 && sys_readfile(newer,bytes,sizeof(bytes))<0;
        kos::console::Logger::Log(mutations ? "vfat-syscall: PASS" : "vfat-syscall: FAIL");
    }
    kos::console::Logger::Log(ok ? "vfat-read: PASS" : "vfat-read: FAIL");
}
