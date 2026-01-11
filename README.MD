# Build on Linux
cmake -S . -B build
cmake --build build --config Release
./build/devlog list

# Build on Windows
cmake -S . -B build
cmake --build build --config Release
.\build\Release\devlog.exe list
