// SPDX-License-Identifier: GPL-3.0-or-later
#include "proof.h"
#include <iostream>
#include <stdexcept>
#include <unistd.h>

int main(int argc, char** argv) {
    try {
        std::string root, stage;
        bool hold = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--root" && i + 1 < argc) root = argv[++i];
            else if (arg == "--stage" && i + 1 < argc) stage = argv[++i];
            else if (arg == "--hold") hold = true;
            else throw std::runtime_error("usage: --root PATH --stage seed|uncommitted|verify|self-test [--hold]");
        }
        if (root.empty() || stage.empty()) throw std::runtime_error("explicit --root and --stage required");
        std::cout << nxrt::android_save_proof::run(root, stage) << std::endl;
        if (hold) while (true) pause();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
