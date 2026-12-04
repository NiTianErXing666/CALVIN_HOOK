// Host-only unit test for the signature parser. The JNI decoding paths are
// compiled out on the host, so only Parse() and the accessors are exercised.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// The parsed argument kinds have no public accessor. Expose the private members
// to the test only; the standard headers above are included first so the macro
// cannot reach into them.
#define private public
#include "jni_decode.h"
#undef private

namespace {

int g_failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

// `kinds` holds one signature char per argument, in order.
void CheckValid(const char* sig, char ret, int nargs, const char* kinds) {
    qtrace::JniDecoder d;
    std::string err = "sentinel";
    const bool ok = d.Parse(sig, &err);
    CHECK(ok);
    CHECK(d.valid());
    CHECK(err.empty());
    CHECK(d.return_type() == ret);
    CHECK(d.arg_count() == nargs);
    CHECK(d.slots_ == nargs);  // AArch64: one register slot per argument
    const size_t nk = std::strlen(kinds);
    CHECK(static_cast<int>(nk) == nargs);
    for (int i = 0; i < nargs && static_cast<size_t>(i) < nk; ++i) {
        CHECK(d.args_[static_cast<size_t>(i)].kind == kinds[i]);
        CHECK(d.args_[static_cast<size_t>(i)].wide);
    }
}

void CheckInvalid(const char* sig) {
    qtrace::JniDecoder d;
    std::string err;
    const bool ok = d.Parse(sig, &err);
    CHECK(!ok);
    CHECK(!d.valid());
    CHECK(!err.empty());
    CHECK(d.arg_count() == 0);
    CHECK(d.return_type() == 'V');
    CHECK(d.slots_ == 0);
}

}  // namespace

int main() {
    // Valid signatures.
    CheckValid("()V", 'V', 0, "");
    CheckValid("(JLjava/lang/String;I)Z", 'Z', 3, "JLI");
    CheckValid("([BLjava/lang/Object;)Ljava/lang/String;", 'L', 2, "[L");
    CheckValid("()[I", '[', 0, "");  // array return type
    CheckValid("(ZBCSIFD)V", 'V', 7, "ZBCSIFD");

    // Malformed signatures.
    CheckInvalid("");
    CheckInvalid("(");
    CheckInvalid("()");
    CheckInvalid("(I)");
    CheckInvalid("()X");
    CheckInvalid("()VL");
    CheckInvalid("(Ljava/lang/String)V");  // missing ';' before the return type

    // A failed Parse() must not keep state from an earlier success.
    {
        qtrace::JniDecoder d;
        std::string err;
        CHECK(d.Parse("(I)V", &err));
        CHECK(!d.Parse("(I", &err));
        CHECK(!d.valid());
        CHECK(d.arg_count() == 0);
        CHECK(d.return_type() == 'V');
    }

    if (g_failures != 0) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all jni_decode tests passed\n");
    return 0;
}
