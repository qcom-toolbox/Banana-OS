/* SPDX-License-Identifier: BSD-2-Clause */
/* Banana OS SDK: stand-in virtual tables of std::type_info's subclasses,
 * which every class with virtual functions points at (RTTI), for C++ code
 * built without libstdc++ (g++ -fno-rtti -fno-exceptions: typeid and
 * dynamic_cast are not supported, so they only need to exist).
 *
 * A file of their own, so that in libc.a they are only taken when nothing
 * else has them: a program linked with libstdc++ gets its real ones, whose
 * dynamic_cast and catch call into them. (In cxxrt.c they came along with
 * __cxa_atexit and stood in for libstdc++'s: dynamic_cast jumped to 0.) */

const void* const cxx_class_ti_vt[8]     __asm__("_ZTVN10__cxxabiv117__class_type_infoE") = { 0 };
const void* const cxx_si_class_ti_vt[8]  __asm__("_ZTVN10__cxxabiv120__si_class_type_infoE") = { 0 };
const void* const cxx_vmi_class_ti_vt[8] __asm__("_ZTVN10__cxxabiv121__vmi_class_type_infoE") = { 0 };
const void* const cxx_fund_ti_vt[8]      __asm__("_ZTVN10__cxxabiv123__fundamental_type_infoE") = { 0 };
const void* const cxx_pointer_ti_vt[8]   __asm__("_ZTVN10__cxxabiv119__pointer_type_infoE") = { 0 };
