#include <filesystem>
#include <iostream>
#include <string>
#include <vector>
#include <unistd.h>

int main(int argc, char** argv) {
    const auto executable = std::filesystem::canonical("/proc/self/exe");
    const auto party = (executable.parent_path() / "prism_s2_party").string();
    std::vector<std::string> args{PRISM_PYTHON, PRISM_RUNNER, "--party-executable", party};
    for (int i = 1; i < argc; ++i) { args.emplace_back(argv[i]); }
    std::vector<char*> pointers;
    for (auto& arg : args) { pointers.push_back(arg.data()); }
    pointers.push_back(nullptr);
    execv(PRISM_PYTHON, pointers.data());
    std::cerr << "cannot start the real-crypto experiment runner\n";
    return 1;
}
