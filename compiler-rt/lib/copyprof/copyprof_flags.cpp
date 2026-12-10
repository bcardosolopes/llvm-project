//===-- copyprof_flags.cpp -----------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file implements the CopyProf runtime flags.
///
//===----------------------------------------------------------------------===//

#include "copyprof_flags.h"

#include "sanitizer_common/sanitizer_common.h"
#include "sanitizer_common/sanitizer_flag_parser.h"
#include "sanitizer_common/sanitizer_flags.h"

#if SANITIZER_ANDROID
extern "C" int __system_property_get(const char *name, char *value);
// PROP_VALUE_MAX from <sys/system_properties.h>.
static constexpr int kAndroidPropValueMax = 92;
#endif

namespace __copyprof {

Flags flags_dont_use;

Flags *flags() { return &flags_dont_use; }

void Flags::SetDefaults() {
#define COPYPROF_FLAG(Type, Name, DefaultValue, Description)                   \
  Name = DefaultValue;
#include "copyprof_flags.inc"
#undef COPYPROF_FLAG
}

void RegisterCopyProfFlags(FlagParser *parser, Flags *f) {
#define COPYPROF_FLAG(Type, Name, DefaultValue, Description)                   \
  RegisterFlag(parser, #Name, Description, &f->Name);
#include "copyprof_flags.inc"
#undef COPYPROF_FLAG
}

void InitializeCopyProfFlags() {
  SetCommonFlagsDefaults();
  Flags *f = flags();
  f->SetDefaults();

  FlagParser parser;
  RegisterCopyProfFlags(&parser, f);
  RegisterCommonFlags(&parser);

#if defined(COPYPROF_HOSTED)
  // A hosted runtime is in every process of the app, so it stays silent
  // unless options ask for reports.
  parser.ParseString("quiet=true");
#endif
  parser.ParseString(__copyprof_default_options());
  parser.ParseStringFromEnv("COPYPROF_OPTIONS");
#if SANITIZER_ANDROID
  // Apps have no environment to set without a wrap.sh.
  char prop[kAndroidPropValueMax];
  if (__system_property_get("copyprof.options", prop) > 0)
    parser.ParseString(prop);
#endif
  InitializeCommonFlags();
}

} // namespace __copyprof

SANITIZER_INTERFACE_WEAK_DEF(const char *, __copyprof_default_options, void) {
  return "";
}
