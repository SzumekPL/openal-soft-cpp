# Compiler launcher: sh compile-slot.sh <slots> <compiler> <arguments...> runs at most <slots> compilers at a time.
# CMakeLists.txt says why. The lock files land in the current directory, which is OpenAL Soft's build directory.
slots=$1
shift
hash=$(printf %s "$*" | cksum | cut -d' ' -f1)
exec flock ".compile-slot-$((hash % slots))" "$@"
