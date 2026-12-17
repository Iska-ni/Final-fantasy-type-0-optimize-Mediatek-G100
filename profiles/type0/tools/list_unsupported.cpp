// Lists every distinct address the framework decodes as Unsupported or generic Vfpu in a
// prepared ELF/PRX, grouped by encoding class. Output: counts and addresses only (no game bytes
// beyond the 32-bit instruction words needed to classify encodings).
//
//   g++ -std=c++20 -O1 -Iinclude profiles/type0/tools/list_unsupported.cpp src/*.cpp -o list_unsupported
//   ./list_unsupported eboot.elf [out.csv]
#include "psprecomp/decoder.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/guest_memory.hpp"
#include "psprecomp/program_analysis.hpp"

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <string>

using namespace psprecomp;

int main(int argc, char **argv) {
    try {
        if (argc < 2) {
            std::fprintf(stderr, "usage: list_unsupported <ELF/PRX> [out.csv]\n");
            return 2;
        }
        const std::uint32_t base = kDefaultPspUserLoadBase;
        auto elf = Elf32Image::from_file(argv[1]);
        GuestMemory memory(elf.required_ram_size(base));
        (void)elf.load_and_relocate(memory, base);
        const auto program = analyze_program(elf, memory, base);

        std::set<std::uint32_t> all;
        for (const auto &f : program.functions) all.insert(f.labels.begin(), f.labels.end());

        struct Row { std::uint32_t pc, word; bool generic_vfpu; };
        std::map<std::string, std::vector<Row>> groups;
        for (std::uint32_t pc : all) {
            const std::uint32_t w = memory.load32(pc);
            const auto d = decode_allegrex(w);
            const bool generic = d.kind == OpcodeKind::Vfpu;
            if (d.kind != OpcodeKind::Unsupported && !generic) continue;
            char key[96];
            // Primary opcode plus the field that selects the VFPU sub-group where relevant.
            std::snprintf(key, sizeof key, "%s op=0x%02X bits25_21=0x%02X bits20_16=0x%02X",
                generic ? "generic-vfpu" : "unsupported", w >> 26, (w >> 21) & 31, (w >> 16) & 31);
            groups[key].push_back({pc, w, generic});
        }
        std::printf("distinct instruction addresses analysed: %zu\n", all.size());
        std::size_t total = 0;
        for (const auto &[k, v] : groups) {
            total += v.size();
            std::printf("%-62s count=%zu first=0x%08X word=0x%08X\n", k.c_str(), v.size(), v[0].pc, v[0].word);
        }
        std::printf("total distinct unsupported/generic-vfpu addresses: %zu in %zu groups\n", total, groups.size());
        if (argc > 2) {
            std::ofstream out(argv[2]);
            out << "pc,word,class,group\n";
            for (const auto &[k, v] : groups)
                for (const auto &r : v) {
                    char b[64];
                    std::snprintf(b, sizeof b, "0x%08X,0x%08X,", r.pc, r.word);
                    out << b << (r.generic_vfpu ? "generic-vfpu" : "unsupported") << ",\"" << k << "\"\n";
                }
        }
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
