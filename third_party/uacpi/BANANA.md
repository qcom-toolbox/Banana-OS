# uACPI integration
Pinned upstream commit: c0edecef62bcac6ce3f783540099190bafadadda
https://github.com/uACPI/uACPI
MIT licence, retained in LICENSE. Source/include files are unmodified.
Banana OS supplies freestanding types in platform/uacpi_types.h and kernel
callbacks in drivers/aml_host.c. The old shutdown/S3 paths remain separate.
