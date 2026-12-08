/*
 * (C) Copyright 2001
 * Wolfgang Denk, DENX Software Engineering, wd@denx.de.
 *
 * SPDX-License-Identifier:	GPL-2.0+
 */

/*
 * Misc functions
 */
#include <common.h>
#include <command.h>

static int do_sleep(cmd_tbl_t *cmdtp, int flag, int argc, char * const argv[])
{
	ulong start = get_timer(0);
	ulong delay;

	if (argc != 2)
		return CMD_RET_USAGE;

	delay = simple_strtoul(argv[1], NULL, 10) * CONFIG_SYS_HZ;

	while (get_timer(start) < delay) {
		if (ctrlc())
			return (-1);

		udelay(100);
	}

	return 0;
}

U_BOOT_CMD(
	sleep ,    2,    1,     do_sleep,
	"delay execution for some time",
	"N\n"
	"    - delay execution for N seconds (N is _decimal_ !!!)"
);

#ifdef CONFIG_CMD_TIMER
static int do_timer(cmd_tbl_t *cmdtp, int flag, int argc, char * const argv[])
{
	static ulong start;

	if (argc != 2)
		return CMD_RET_USAGE;

	if (!strcmp(argv[1], "start"))
		start = get_timer(0);

	if (!strcmp(argv[1], "get")) {
		ulong msecs = get_timer(start) * 1000 / CONFIG_SYS_HZ;
		printf("%ld.%03d\n", msecs / 1000, (int)(msecs % 1000));
	}

	return 0;
}

U_BOOT_CMD(
	timer,    2,    1,     do_timer,
	"access the system timer",
	"start - Reset the timer reference.\n"
	"timer get   - Print the time since 'start'."
);
#endif
/*
 * bootdiag / bootguard - U-Boot boot diagnostic + integrity check + auth gate
 * 넣을 위치: common/cmd_misc.c 맨 아래 (이전 bootdiag 코드는 지우고 이걸로 교체)
 *
 * [명령어]
 *   bootdiag            : 부팅 설정 진단 (bootcmd, bootargs, kernel, dtb + CRC 무결성)
 *   bootdiag save       : 현재 kernel/dtb 의 CRC32 를 기준값으로 등록 (그 뒤 saveenv)
 *   bootdiag setpw <pw> : 관리자 패스워드 설정 (CRC32 값만 저장, 그 뒤 saveenv)
 *   bootguard           : 검증 데이터 봉인 → 진단 → (FAIL 이면 패스워드) → 봉인 확인 → 부팅
 *   bootdiag seal       : 검증 데이터(CRC 기준값, 패스워드 해시)를 보호 메모리 영역에 올리고 봉인
 *   bootdiag verify     : 보호 메모리 영역이 손상·변조되지 않았는지 확인
 *
 * [4단계: 보호 메모리 영역]
 *   diag_vaddr  : 기본 0x20000000 (커널·initrd 를 올리는 주소보다 위쪽)
 *   영역 구조   : magic | kcrc | fcrc | pwcrc | selfcrc (앞 4개 필드의 CRC32)
 *   시연        : bootdiag seal → mw.l 20000004 deadbeef → bootdiag verify → Corrupted
 *
 * [환경변수]
 *   diag_part   : 기본 "1:1"   (mmc 1번 SD카드, 1번 FAT 부트 파티션)
 *   diag_kernel : 기본 "image.gz"
 *   diag_fdt    : 기본 "meson64_odroidc4.dtb"
 *   diag_kcrc   : kernel CRC32 기준값 (bootdiag save 로 등록)
 *   diag_fcrc   : dtb CRC32 기준값    (bootdiag save 로 등록)
 *   diag_pwcrc  : 패스워드의 CRC32 (없으면 기본 패스워드 "kmou")
 *   bootcmd_orig: 원래 부팅 명령 (run boot_default)
 */

#include <u-boot/crc.h>

#define DIAG_DEFAULT_PW "kmou"

static const char *diag_env_or(const char *name, const char *def)
{
	const char *v = getenv(name);
	return (v && *v) ? v : def;
}

static unsigned long diag_loadaddr(void)
{
	return simple_strtoul(diag_env_or("loadaddr", "0x1080000"), NULL, 16);
}

/* FAT 파티션에 파일이 있으면 1 */
static int diag_file_exists(const char *part, const char *file)
{
	char cmd[128];

	snprintf(cmd, sizeof(cmd), "fatsize mmc %s %s", part, file);
	return run_command(cmd, 0) == 0;
}

/* 파일을 loadaddr 에 읽는다. 성공 0, 실패 -1. 크기는 *size 로 */
static int diag_load(const char *part, const char *file, unsigned long *size)
{
	char cmd[128];

	snprintf(cmd, sizeof(cmd), "fatload mmc %s %lx %s",
		 part, diag_loadaddr(), file);
	if (run_command(cmd, 0) != 0)
		return -1;
	*size = simple_strtoul(diag_env_or("filesize", "0"), NULL, 16);
	return 0;
}

/* 파일의 CRC32 계산. 성공 0, 실패 -1 */
static int diag_file_crc(const char *part, const char *file, unsigned long *crc)
{
	unsigned long size;

	if (diag_load(part, file, &size) != 0)
		return -1;
	*crc = crc32(0, (const unsigned char *)diag_loadaddr(), size);
	return 0;
}

static int diag_find(const char *buf, unsigned long len, const char *key)
{
	unsigned long i, klen = strlen(key);

	if (len < klen)
		return 0;
	for (i = 0; i + klen <= len; i++)
		if (memcmp(buf + i, key, klen) == 0)
			return 1;
	return 0;
}

/* 1 = boot.ini 에 root= 있음, 0 = 없음, -1 = 읽기 실패 */
static int diag_bootini_has_root(const char *part)
{
	unsigned long size;

	if (diag_load(part, "boot.ini", &size) != 0)
		return -1;
	return diag_find((const char *)diag_loadaddr(), size, "root=");
}

/* 파일 존재 + CRC 무결성 검사. 오류면 1 반환 */
static int diag_check_file(const char *label, const char *part,
			   const char *file, const char *crcvar)
{
	const char *stored = getenv(crcvar);
	unsigned long crc, ref;

	if (!diag_file_exists(part, file)) {
		printf("[FAIL] %-12s : File not found (%s)\n", label, file);
		return 1;
	}
	if (!stored || !*stored) {
		printf("[PASS] %-12s : Found (CRC not registered)\n", label);
		return 0;
	}
	if (diag_file_crc(part, file, &crc) != 0) {
		printf("[FAIL] %-12s : Read error\n", label);
		return 1;
	}
	ref = simple_strtoul(stored, NULL, 16);
	if (crc != ref) {
		printf("[FAIL] %-12s : Modified (CRC %08lx != %08lx)\n",
		       label, crc, ref);
		return 1;
	}
	printf("[PASS] %-12s : Found, CRC OK\n", label);
	return 0;
}

/* 진단 실행. 오류 개수 반환 */
static int diag_run(void)
{
	const char *bootcmd  = getenv("bootcmd");
	const char *bootargs = getenv("bootargs");
	const char *part     = diag_env_or("diag_part", "1:1");
	const char *kernel   = diag_env_or("diag_kernel", "image.gz");
	const char *fdt      = diag_env_or("diag_fdt", "meson64_odroidc4.dtb");
	int errors = 0;
	int r;

	printf("\n========== BOOT DIAGNOSTIC ==========\n\n");

	/* 1. bootcmd */
	if (!bootcmd || !*bootcmd) {
		printf("[FAIL] bootcmd      : Not set\n");
		errors++;
	} else {
		printf("[PASS] bootcmd      : Valid\n");
	}

	/* 2. bootargs */
	if (bootargs && *bootargs) {
		if (strstr(bootargs, "root=")) {
			printf("[PASS] bootargs     : Valid\n");
		} else {
			printf("[FAIL] bootargs     : Invalid root device\n");
			errors++;
		}
	} else {
		r = diag_bootini_has_root(part);
		if (r == 1) {
			printf("[PASS] bootargs     : Valid (boot.ini)\n");
		} else if (r == 0) {
			printf("[FAIL] bootargs     : Invalid root device (boot.ini)\n");
			errors++;
		} else {
			printf("[FAIL] bootargs     : boot.ini not found\n");
			errors++;
		}
	}

	/* 3, 4. Kernel / Device Tree : 존재 + 무결성 */
	errors += diag_check_file("Kernel Image", part, kernel, "diag_kcrc");
	errors += diag_check_file("Device Tree", part, fdt, "diag_fcrc");

	printf("\n");
	if (errors == 0)
		printf("[RESULT] Boot configuration is valid.\n");
	else
		printf("[RESULT] %d error%s detected.\n",
		       errors, errors > 1 ? "s" : "");
	printf("=====================================\n\n");

	return errors;
}

/* 현재 kernel/dtb CRC 를 기준값으로 등록 */
static int diag_save(void)
{
	const char *part   = diag_env_or("diag_part", "1:1");
	const char *kernel = diag_env_or("diag_kernel", "image.gz");
	const char *fdt    = diag_env_or("diag_fdt", "meson64_odroidc4.dtb");
	unsigned long kcrc, fcrc;
	char buf[16];

	if (diag_file_crc(part, kernel, &kcrc) != 0 ||
	    diag_file_crc(part, fdt, &fcrc) != 0) {
		printf("Error: cannot read kernel or dtb\n");
		return CMD_RET_FAILURE;
	}
	snprintf(buf, sizeof(buf), "%08lx", kcrc);
	setenv("diag_kcrc", buf);
	snprintf(buf, sizeof(buf), "%08lx", fcrc);
	setenv("diag_fcrc", buf);
	printf("Registered: kernel=%08lx dtb=%08lx\n", kcrc, fcrc);
	printf("Run 'saveenv' to keep these values.\n");
	return CMD_RET_SUCCESS;
}

/* ---------- 4단계: 검증 데이터 보호 메모리 영역 ---------- */

#define DIAG_VMAGIC 0x44494147	/* "DIAG" */

struct diag_vblock {
	u32 magic;
	u32 kcrc;
	u32 fcrc;
	u32 pwcrc;
	u32 selfcrc;	/* 위 4개 필드의 CRC32 */
};

static struct diag_vblock *diag_vblock_ptr(void)
{
	return (struct diag_vblock *)
		simple_strtoul(diag_env_or("diag_vaddr", "0x20000000"), NULL, 16);
}

static u32 diag_env_hex(const char *name)
{
	const char *v = getenv(name);
	return (v && *v) ? (u32)simple_strtoul(v, NULL, 16) : 0;
}

static u32 diag_vblock_selfcrc(volatile struct diag_vblock *vb)
{
	u32 tmp[4];

	tmp[0] = vb->magic;
	tmp[1] = vb->kcrc;
	tmp[2] = vb->fcrc;
	tmp[3] = vb->pwcrc;
	return crc32(0, (const unsigned char *)tmp, sizeof(tmp));
}

/* 환경변수의 검증 데이터를 보호 영역에 올리고 봉인 */
static void diag_seal(void)
{
	volatile struct diag_vblock *vb = diag_vblock_ptr();

	vb->magic = DIAG_VMAGIC;
	vb->kcrc  = diag_env_hex("diag_kcrc");
	vb->fcrc  = diag_env_hex("diag_fcrc");
	vb->pwcrc = getenv("diag_pwcrc") ? diag_env_hex("diag_pwcrc") :
		    crc32(0, (const unsigned char *)DIAG_DEFAULT_PW,
			  strlen(DIAG_DEFAULT_PW));
	vb->selfcrc = diag_vblock_selfcrc(vb);
}

/* 보호 영역 확인. 정상 0, 손상 1 */
static int diag_verify(int verbose)
{
	volatile struct diag_vblock *vb = diag_vblock_ptr();
	int bad = (vb->magic != DIAG_VMAGIC) ||
		  (vb->selfcrc != diag_vblock_selfcrc(vb));

	if (verbose || bad)
		printf("[%s] Verify Data  : %s (0x%08lx)\n",
		       bad ? "FAIL" : "PASS",
		       bad ? "Corrupted" : "Intact",
		       (unsigned long)vb);
	return bad;
}

static int do_bootdiag(cmd_tbl_t *cmdtp, int flag,
		       int argc, char * const argv[])
{
	char buf[16];

	if (argc == 1)
		return diag_run() ? CMD_RET_FAILURE : CMD_RET_SUCCESS;

	if (argc == 2 && strcmp(argv[1], "save") == 0)
		return diag_save();

	if (argc == 2 && strcmp(argv[1], "seal") == 0) {
		diag_seal();
		printf("Verify data sealed at 0x%08lx\n",
		       (unsigned long)diag_vblock_ptr());
		return CMD_RET_SUCCESS;
	}

	if (argc == 2 && strcmp(argv[1], "verify") == 0)
		return diag_verify(1) ? CMD_RET_FAILURE : CMD_RET_SUCCESS;

	if (argc == 3 && strcmp(argv[1], "setpw") == 0) {
		snprintf(buf, sizeof(buf), "%08lx",
			 (unsigned long)crc32(0, (const unsigned char *)argv[2],
					      strlen(argv[2])));
		setenv("diag_pwcrc", buf);
		printf("Password set. Run 'saveenv' to keep it.\n");
		return CMD_RET_SUCCESS;
	}

	return CMD_RET_USAGE;
}

U_BOOT_CMD(
	bootdiag, 3, 0, do_bootdiag,
	"diagnose boot configuration",
	"        - check bootcmd, bootargs, kernel, dtb (+ CRC)\n"
	"bootdiag save       - register current kernel/dtb CRC32\n"
	"bootdiag setpw <pw> - set admin password\n"
	"bootdiag seal       - load verify data into protected RAM and seal\n"
	"bootdiag verify     - check protected RAM is intact\n"
);

/* 입력한 패스워드가 맞으면 1 (보호 메모리 영역의 해시와 비교) */
static int diag_pw_ok(const char *input)
{
	volatile struct diag_vblock *vb = diag_vblock_ptr();
	u32 crc = crc32(0, (const unsigned char *)input, strlen(input));

	return crc == vb->pwcrc;
}

/* 보호 영역 확인 후 원래 부팅. 손상이면 부팅 차단 */
static int diag_boot(void)
{
	if (diag_verify(1)) {
		printf("Verify data corrupted. Boot blocked.\n");
		return CMD_RET_FAILURE;
	}
	return run_command("run bootcmd_orig", 0);
}

static int do_bootguard(cmd_tbl_t *cmdtp, int flag,
			int argc, char * const argv[])
{
	char buf[32];
	int n, c, tries;

	diag_seal();			/* 검증 데이터를 보호 영역에 올리고 봉인 */

	if (diag_run() == 0)
		return diag_boot();

	printf("!!! WARNING: boot configuration problem detected !!!\n");
	printf("Enter admin password to boot anyway (ESC: prompt)\n\n");

	for (tries = 0; tries < 3; tries++) {
		printf("Password: ");
		n = 0;
		while ((c = getc()) != '\r' && c != '\n') {
			if (c == 0x1b) {		/* ESC → 프롬프트로 */
				printf("\nBoot stopped. Back to prompt.\n");
				return CMD_RET_SUCCESS;
			}
			if ((c == 0x08 || c == 0x7f) && n > 0) {	/* 백스페이스 */
				n--;
				puts("\b \b");
				continue;
			}
			if (n < (int)sizeof(buf) - 1 && c >= 0x20) {
				buf[n++] = c;
				putc('*');
			}
		}
		buf[n] = '\0';
		puts("\n");

		if (diag_pw_ok(buf)) {
			printf("Access granted. Booting...\n");
			return diag_boot();
		}
		printf("Wrong password (%d/3)\n", tries + 1);
		if (diag_verify(0)) {	/* 대기 중에 보호 영역이 손상되면 즉시 차단 */
			printf("Boot blocked.\n");
			return CMD_RET_FAILURE;
		}
	}

	printf("Too many failures. Resetting...\n");
	do_reset(NULL, 0, 0, NULL);
	return CMD_RET_FAILURE;
}

U_BOOT_CMD(
	bootguard, 1, 0, do_bootguard,
	"diagnose, then boot or require password",
	"- seal -> diagnose -> (password if FAIL) -> verify -> boot\n"
);
