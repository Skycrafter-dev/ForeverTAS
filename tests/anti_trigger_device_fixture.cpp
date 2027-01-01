#include "conditions/condition_program.h"

#include <array>
#include <cstdint>
#include <iomanip>
#include <iostream>

int main() {
    using namespace forevertas;
    using forevervalidator::experimental::PhysicsSandboxStateView;
    ConditionTrigger box;
    box.name = "Gate";
    box.sizeX = box.sizeY = box.sizeZ = 2.0;
    const auto compiled = CompileConditionScript(
            "always 0.02-0.04: (race.time <= 0.02 and outside(\"Gate\")) "
            "or (race.time > 0.02 and avoids(\"Gate\"))", {}, {box});
    if (!compiled.program || compiled.program->cuda.windows.size() != 1u) return 1;
    const auto &window = compiled.program->cuda.windows.front();

    using P = std::array<float, 3>;
    struct Case { const char *name; P a,b,c,d; bool keep; };
    const Case cases[] = {
        {"outside", {-3,0,0},{-3,0,0},{-3,0,0},{-3,0,0}, true},
        {"crossing at 30", {-3,0,0},{-3,0,0},{3,0,0},{3,0,0}, false},
        {"crossing before window", {-3,0,0},{3,0,0},{3,0,0},{3,0,0}, true},
        {"grazing edge", {-3,1,1},{-3,1,1},{3,1,1},{3,1,1}, false},
        {"separate diagonal", {-3,0,0},{-3,0,0},{0,3,0},{0,3,0}, true},
        {"inside at first tick", {-3,0,0},{0,0,0},{3,0,0},{3,0,0}, false},
        {"last tick crossing", {-3,0,0},{-3,0,0},{-3,0,0},{3,0,0}, false},
        {"very fast crossing", {-1000000,0,0},{-1000000,0,0},{1000000,0,0},{1000000,0,0}, false},
        {"through near but above", {-3,1.1f,0},{-3,1.1f,0},{3,1.1f,0},{3,1.1f,0}, true},
    };
    const auto state = [](P p, std::uint32_t time) {
        PhysicsSandboxStateView s{};
        s.timeMs = time;
        s.car.position = {p[0],p[1],p[2]};
        return s;
    };
    for (const auto &row : cases) {
        auto previous = state(row.a, 10u);
        ConditionWindowState summary;
        std::uint32_t ms = 20u;
        for (const auto p : {row.b,row.c,row.d}) {
            const auto next = state(p, ms);
            compiled.program->Tick(previous, next, {}, summary);
            previous = next;
            ms += 10u;
        }
        if (compiled.program->Met(summary) != row.keep) {
            std::cerr << "invalid CPU fixture expectation: " << row.name << '\n';
            return 1;
        }
    }

    std::cout << "// Emitted from ForeverTAS's real compiler; do not hand-edit.\n"
              << "struct FixtureOp { unsigned opcode, value; double x,y,z; };\n"
              << "struct FixtureTrial { float points[4][3]; int keep; };\n"
              << "constexpr int kWindowFrom = " << window.fromMs << ";\n"
              << "constexpr int kWindowTo = " << window.toMs << ";\n"
              << "constexpr FixtureOp kOps[] = {\n";
    for (const auto &op : window.instructions) {
        std::cout << "    {" << static_cast<unsigned>(op.opcode) << ','
                  << static_cast<unsigned>(op.value) << ',' << std::hexfloat
                  << op.x << ',' << op.y << ',' << op.z << "},\n";
    }
    std::cout << "};\nconstexpr FixtureTrial kCases[] = {\n";
    for (const auto &row : cases) {
        std::cout << "    {{";
        for (const auto p : {row.a,row.b,row.c,row.d})
            std::cout << '{' << p[0] << "f," << p[1] << "f," << p[2] << "f},";
        std::cout << "}," << row.keep << "}, // " << row.name << '\n';
    }
    std::cout << "};\n";
}
