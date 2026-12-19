// RP-044 external SeedA translation unit.
// The kernel is the RP-042 compiler-qualified TRC schedule, renamed so it can
// coexist with the excluded production SeedA symbol. It is compiled without
// the global -maxrregcount cap. The support headers also define unused host
// helpers; rename them so the host link cannot collide with the production TU.
#define SeedA SeedA_rp044
#define sipblock rp044_sipblock
#define verify rp044_verify
#define setheader rp044_setheader
#define timestamp rp044_timestamp
#define print_log rp044_print_log
#define setkeys rp044_setkeys
#define siphash24 rp044_siphash24
#define dipnode rp044_dipnode
#define LAST_ERROR_REASON rp044_LAST_ERROR_REASON
#define errstr rp044_errstr
#include "rp042_seeda_kernel_rp044.cu"
#undef SeedA
#undef sipblock
#undef verify
#undef setheader
#undef timestamp
#undef print_log
#undef setkeys
#undef siphash24
#undef dipnode
#undef LAST_ERROR_REASON
#undef errstr

extern "C" void rp044_launch_seeda(const siphash_keys &sipkeys,
                                   ulonglong4 *buffer, u32 *indexes,
                                   unsigned blocks, unsigned tpb,
                                   cudaStream_t stream) {
  SeedA_rp044<RP042_MAXOUT><<<blocks, tpb, 0, stream>>>(sipkeys, buffer, indexes);
}

extern "C" void rp044_seeda_clear_fault() {
  unsigned zero = 0;
  cudaMemcpyToSymbol(rp042_trim_fault, &zero, sizeof(zero));
}

extern "C" unsigned rp044_seeda_read_fault() {
  unsigned fault = 0;
  cudaMemcpyFromSymbol(&fault, rp042_trim_fault, sizeof(fault));
  return fault;
}
