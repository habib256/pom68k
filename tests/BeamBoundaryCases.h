#pragma once
#include "VideoBeam.h"
#include <string>
#include <utility>
#include <vector>

template<class Check>
void beamBoundaryCases(Check check) {
    using Runs = std::vector<std::pair<int, int>>;
    for (int rows : {342, 384, 480, 768}) {
        VideoBeam b;
        const int active = rows * 10, frame = active + 500;
        auto pump = [&]() {
            Runs runs;
            b.pumpRows([&](int a, int z) { runs.emplace_back(a, z); });
            return runs;
        };
        auto test = [&](bool ok, std::string name) {
            check(ok, (name + " / " + std::to_string(rows) + " rows").c_str());
        };
        b.setGeometry(frame, active, rows + 50, rows);
        b.setPos(100);
        pump();
        b.setPos(0);
        b.setPos(20);
        test(pump() == Runs{{10, rows}, {0, 2}}, "position wrap survives resampling");
        b.setPos(20, 1);
        b.setPos(40, 1);
        test(pump() == Runs{{2, rows}, {0, 4}}, "sequence wrap survives resampling");
        b.setPos(0, 1);
        b.setGeometry(frame, active, rows + 51, rows);
        test(pump().empty(), "mode change discards pending wrap");
        b.setPos(100, 1);
        pump();
        b.setGeometry(0, 0, 0, 0);
        b.setGeometry(frame, active, rows + 51, rows);
        b.setPos(120, 1);
        test(pump() == Runs{{0, 12}}, "restore geometry after signal loss");
        for (int span : {0, frame + 1}) {
            b.setGeometry(frame, span, rows, rows);
            b.setPos(frame / 2, 1);
            pump();
            b.setGeometry(frame, span, rows, rows);
            b.setPos(frame / 2, 1);
            test(pump().empty(), span ? "repeat oversized active" : "repeat zero active");
        }
        b.setGeometry(INT64_MAX, INT64_MAX - 1, rows + 50, rows);
        b.setPos(INT64_MAX - 2, 1);
        test(b.line() == rows + 49 && b.scannedRows() == rows - 1,
             "last active cycle of wide frame");
    }
}
