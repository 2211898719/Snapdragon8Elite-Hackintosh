#pragma once
#include <cerrno>
#include <cstring>
#define OID_AUTO (-1)
#define CTLTYPE_INT 2
#define CTLFLAG_RW 0xc0000000
#define CTLFLAG_LOCKED 0x00400000
#define CTLFLAG_OID2 0x00100000
#define SYSCTL_OID_VERSION 1
struct sysctl_req { void *newptr; size_t newlen; };
struct sysctl_oid {
    void *oid_parent; int oid_number; int oid_kind; void *oid_arg1; int oid_arg2;
    const char *oid_name; int (*oid_handler)(struct sysctl_oid *, void *, int, struct sysctl_req *);
    const char *oid_fmt; const char *oid_descr; int oid_version;
};
inline int sysctl__machdep_children = 0;
#define SYSCTL_DECL(x) extern int sysctl_##x##_children
inline void sysctl_register_oid(struct sysctl_oid *) {}
inline int sysctl_handle_int(struct sysctl_oid *, int *v, int, struct sysctl_req *req)
{
    if (req && req->newptr && req->newlen >= sizeof(int)) {
        std::memcpy(v, req->newptr, sizeof(int));
    }
    return 0;
}
