#ifndef DCP_ACOUSTIC_EXPORT_H
#define DCP_ACOUSTIC_EXPORT_H

#if defined(_WIN32)
#if defined(DCP_ACOUSTIC_BUILD)
#define DCP_ACOUSTIC_API __declspec(dllexport)
#else
#define DCP_ACOUSTIC_API __declspec(dllimport)
#endif
#else
#define DCP_ACOUSTIC_API __attribute__((visibility("default")))
#endif

#endif  // DCP_ACOUSTIC_EXPORT_H
