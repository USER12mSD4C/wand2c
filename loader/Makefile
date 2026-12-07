CC ?= cc
AR ?= ar
CFLAGS ?= -O2 -fPIC -std=c11 -Wall -Wextra -Werror
CPPFLAGS ?= -I../include

P46_SRC := ../src/loader/p46_loader.c
P46_HDR := ../include/wand_p46.h
ELF_SRC := ../src/loader/elf_loader.c
ELF_HDR := ../include/wand_elf.h

all: libwand_p46.a libwand_p46.so libwand_elf.a libwand_elf.so

libwand_p46.a: $(P46_SRC) $(P46_HDR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $(P46_SRC) -o p46_loader.o
	$(AR) rcs $@ p46_loader.o

libwand_p46.so: $(P46_SRC) $(P46_HDR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -shared $(P46_SRC) -o $@

elf_loader.o: $(ELF_SRC) $(ELF_HDR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $(ELF_SRC) -o elf_loader.o

libwand_elf.a: elf_loader.o
	$(AR) rcs $@ elf_loader.o

libwand_elf.so: $(ELF_SRC) $(ELF_HDR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -shared $(ELF_SRC) -o $@

clean:
	rm -f p46_loader.o libwand_p46.a libwand_p46.so
	rm -f elf_loader.o libwand_elf.a libwand_elf.so

.PHONY: all clean
