#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace qtrace {

struct JniValue {
    int index = -1;      // 0 = JNIEnv*, 1 = jobject/jclass, then the signature
    char type = 0;       // JNI signature char ('L', '[', 'I', 'J', 'F', 'D', ...)
    char text[192] = {0};
    bool has_text = false;
};

// Parses a Java method signature and decodes JNI call arguments through the
// JNIEnv pointer. Only the JNI functions needed for decoding are called.
class JniDecoder {
public:
    bool Parse(const char* signature, std::string* err);
    bool valid() const { return valid_; }
    char return_type() const { return ret_; }
    int arg_count() const { return static_cast<int>(args_.size()); }

    // env = x0, this = x1, then args in x2... `gpr` holds x0..x8 (9 entries).
    void DecodeArgs(void* env, const uint64_t* gpr, int ngpr, std::vector<JniValue>* out);

    // Decodes a return value; writes a textual form into out (pointer, numeric
    // or string). Returns false when there is nothing useful to print.
    bool DecodeReturn(void* env, uint64_t x0, char* out, size_t cap);

private:
    struct Arg {
        char kind;   // 'Z','B','C','S','I','J','F','D','L','['
        bool wide;   // takes one register slot (always true on AArch64 ABI)
    };
    bool valid_ = false;
    char ret_ = 'V';
    std::vector<Arg> args_;
    int slots_ = 0;  // register slots consumed after env/this

    static void DescribeObject(void* env, uint64_t handle, char* out, size_t cap);
    static void DescribeString(void* env, uint64_t handle, char* out, size_t cap);
    static void DescribeArray(void* env, uint64_t handle, char* out, size_t cap);
};

}  // namespace qtrace
