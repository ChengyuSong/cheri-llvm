// [LLM-generated] RC-66 steps 7/8: [[clang::cheri_span_fields]] emits one assumed !cheri.inv record
// (ABI-OBJINV-DRAFT 2.5', 4.2'): end/count items, "a<=b" relation items, dotted member paths, and an
// "if=FLAG" guard for a one-bit bit-field. A guard that is not a one-bit bit-field, or a missing
// field, drops the whole record.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O1 -emit-llvm -o - %s | FileCheck %s

struct [[clang::cheri_span_fields("b", "e", "end"), clang::cheri_span_fields("b", "c", "end", "e<=c")]] Vec {
  int *b; int *e; int *c;
};
struct L { unsigned long is_long : 1; unsigned long cap : 63; unsigned long size; char *data; };
struct [[clang::cheri_span_fields("r.l.data", "r.l.size", "count", "if=r.l.is_long")]] Str {
  union { L l; char s[24]; } r;
};
struct [[clang::cheri_span_fields("r.l.data", "r.l.size", "count", "if=r.l.size")]] BadGuard {
  union { L l; char s[24]; } r;
};
struct [[clang::cheri_span_fields("d", "nope", "count")]] Missing { int *d; long n; };

long use(Vec *v, Str *s, BadGuard *g, Missing *m) { return (v->e - v->b) + s->r.l.size + g->r.l.size + m->n; }

// CHECK: !cheri.inv = !{![[V:[0-9]+]], ![[S:[0-9]+]]}
// CHECK-DAG: ![[V]] = !{i64 {{-?[0-9]+}}, !"_ZTS3Vec", i64 24, !{{[0-9]+}}, !"p=0,e=@8,esz=4;p=0,e=@16,esz=4;r=@8:p<=@16:p", !"st=assumed,org=src"}
// CHECK-DAG: ![[S]] = !{i64 {{-?[0-9]+}}, !"_ZTS3Str", i64 24, {{.*}}, !"p=16,n=@8,esz=1,if=@0:1&1=1", !"st=assumed,org=src"}
// CHECK-NOT: BadGuard{{.*}}st=assumed
// CHECK-NOT: Missing{{.*}}st=assumed
