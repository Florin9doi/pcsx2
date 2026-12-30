// raw2vhd SRC.raw DST.vhd SIZE_GIB: convert a raw HDD image to a dynamic VHD of SIZE_GIB GiB (minivhd, as PCSX2 uses it),
// copying only the non-zero 2 MB blocks of SRC. DST must not exist. Used for the PSX dumps (40 GiB) extended to the
// size of the real drive, see psxhdd.py. Build from the repository root:
//   cc -O2 -o raw2vhd tools/raw2vhd.c 3rdparty/minivhd/src/*.c -I3rdparty/minivhd/src
#include "minivhd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

int main(int argc, char** argv)
{
	if (argc != 4) { fprintf(stderr, "usage: raw2vhd SRC.raw DST.vhd SIZE_GIB\n"); return 1; }
	FILE* in = fopen(argv[1], "rb");
	if (!in) { perror(argv[1]); return 1; }
	const uint64_t size = strtoull(argv[3], NULL, 0) << 30;
	FILE* out = fopen(argv[2], "w+bx");
	if (!out) { perror(argv[2]); return 1; }
	int err = 0;
	MVHDMeta* vhd = mvhd_create_file(out, size, &err);
	if (!vhd) { fprintf(stderr, "create: %s\n", mvhd_strerr(err)); return 1; }
	enum { BLK = 2 << 20 };
	static uint8_t buf[BLK], zero[BLK];
	uint64_t off = 0, used = 0;
	size_t n;
	while ((n = fread(buf, 1, BLK, in)) > 0)
	{
		if (n % 512) { fprintf(stderr, "source size is not a multiple of 512\n"); return 1; }
		if (off + n > size) { fprintf(stderr, "source is larger than the VHD\n"); return 1; }
		if (memcmp(buf, zero, n) != 0)
		{
			if (mvhd_write_sectors(vhd, (uint32_t)(off / 512), (int)(n / 512), buf) != 0)
				{ fprintf(stderr, "write at %llu: %s\n", (unsigned long long)off, mvhd_strerr(mvhd_get_error(vhd))); return 1; }
			used += n;
		}
		off += n;
		if ((off & ((1ULL << 30) - 1)) == 0)
			fprintf(stderr, "\r%llu GiB", (unsigned long long)(off >> 30));
	}
	if (mvhd_flush(vhd) != 0) { fprintf(stderr, "flush failed\n"); return 1; }
	mvhd_close(vhd);
	fclose(out);
	fprintf(stderr, "\rcopied %llu MiB of %llu GiB, VHD size %llu GiB\n", (unsigned long long)(used >> 20),
		(unsigned long long)(off >> 30), (unsigned long long)(size >> 30));
	return 0;
}
