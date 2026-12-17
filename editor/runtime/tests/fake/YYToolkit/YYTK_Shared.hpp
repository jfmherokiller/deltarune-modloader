#pragma once
// Deliberately synthetic, minimal engine seam. Does not load YYTK or emulate runner ownership.
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
namespace Aurie {
enum AurieStatus { AURIE_SUCCESS, AURIE_OBJECT_NOT_FOUND, AURIE_INVALID_PARAMETER, AURIE_ACCESS_DENIED };
inline bool AurieSuccess(AurieStatus s) { return s == AURIE_SUCCESS; }
}
namespace YYTK {
enum RValueType : uint32_t { VALUE_REAL=0, VALUE_STRING=1, VALUE_ARRAY=2, VALUE_PTR=3, VALUE_UNDEFINED=5, VALUE_OBJECT=6, VALUE_INT32=7, VALUE_INT64=10, VALUE_NULL=12, VALUE_BOOL=13, VALUE_REF=15 };
constexpr int NULL_INDEX = -1;
struct CInstance { int id = 0; };
struct RValue {
    union { int32_t m_i32; int64_t m_i64; double m_Real; void* m_Pointer; CInstance* m_Instance; };
    uint32_t m_Flags = 0;
    RValueType m_Kind = VALUE_UNDEFINED;
    RValue() : m_i64(0) {}
    RValue(int32_t n) : m_i64(n), m_Kind(VALUE_INT64) {}
    RValue(CInstance* p) : m_Instance(p), m_Kind(VALUE_OBJECT) {}
    RValue(double d) : m_Real(d), m_Kind(VALUE_REAL) {}
    RValue(bool b) : m_Real(b ? 1.0 : 0.0), m_Kind(VALUE_BOOL) {}
    // SYNTHETIC string ownership: interned for the test process lifetime (no refcounting).
    RValue(std::string_view text) : m_Pointer(const_cast<char*>(Intern(text))), m_Kind(VALUE_STRING) {}
    const char* ToCString() const { return static_cast<const char*>(m_Pointer); }
    static const char* Intern(std::string_view text) { static std::vector<std::string*> pool; pool.push_back(new std::string(text)); return pool.back()->c_str(); }
};
}
// The real feature IDs, YYTKHasFeature helper and the fork DLL's support table (dependency-free).
#include "../../../../../external/YYToolkit/YYToolkit/source/YYTK/Module Interface/MI_Features.hpp"
namespace YYTK {
struct YYTKInterface {
public:
    virtual ~YYTKInterface() = default;
    // SYNTHETIC version/feature seams; default to the pinned fork (5.1, ROADMAP 21/22 fixes).
    virtual void QueryVersion(short& major, short& minor, short& patch) { major = 5; minor = 1; patch = 0; }
    virtual bool HasFeature(YYTKFeature feature) { return YkIsFeatureSupported(feature); }
    virtual Aurie::AurieStatus GetGlobalInstance(CInstance**) = 0;
    virtual Aurie::AurieStatus GetInstanceObject(int32_t,CInstance*&) = 0;
    virtual Aurie::AurieStatus GetBuiltin(const char*,CInstance*,int,RValue&) = 0;
    virtual Aurie::AurieStatus CallBuiltinEx(RValue&,const char*,CInstance*,CInstance*,const std::vector<RValue>&) = 0;
    virtual Aurie::AurieStatus EnumInstanceMembers(RValue,std::function<bool(const char*,RValue*)>) = 0;
    // Write-path seams; the sampler never calls them.
    virtual Aurie::AurieStatus GetInstanceMember(RValue,const char*,RValue*&) { return Aurie::AURIE_OBJECT_NOT_FOUND; }
    virtual Aurie::AurieStatus SetBuiltin(const char*,CInstance*,int,RValue&) { return Aurie::AURIE_OBJECT_NOT_FOUND; }
};
}
