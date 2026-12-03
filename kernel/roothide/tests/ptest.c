// SPDX-License-Identifier: GPL-2.0
// Teste do filtro de raiz (pristine_roothide) dentro de um kernel Linux real (UML).
// Roda como /init no initramfs; com argv[0] = /bin/pt age como ferramenta de listagem (libc).
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <glob.h>
#include <grp.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/fsuid.h>
#include <unistd.h>

#define PARAMS "/sys/module/pristine_roothide/parameters/"

static int npass, nfail, nskip;

static void say(const char *tag, const char *fmt, va_list ap)
{
	printf("%-5s ", tag);
	vprintf(fmt, ap);
	printf("\n");
	fflush(stdout);
}
static void ok(int cond, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (cond) { npass++; say("PASS", fmt, ap); } else { nfail++; say("FAIL", fmt, ap); }
	va_end(ap);
}
static void skip(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	nskip++;
	say("SKIP", fmt, ap);
	va_end(ap);
}

static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* junta nomes ordenados com '|' */
static void join_sorted(char **v, int n, char *out, size_t sz)
{
	qsort(v, n, sizeof(*v), cmp);
	out[0] = 0;
	for (int i = 0; i < n; i++) {
		if (i) strncat(out, "|", sz - strlen(out) - 1);
		strncat(out, v[i], sz - strlen(out) - 1);
	}
}

/* opendir/readdir (libc, que acaba em getdents64) */
static int list_libc(const char *path, char *out, size_t sz)
{
	DIR *d = opendir(path);
	char *v[512]; int n = 0;
	if (!d) { snprintf(out, sz, "ERRO:%s", strerror(errno)); return -errno; }
	struct dirent *e;
	while ((e = readdir(d)) && n < 512) v[n++] = strdup(e->d_name);
	closedir(d);
	join_sorted(v, n, out, sz);
	for (int i = 0; i < n; i++) free(v[i]);
	return 0;
}

struct ent { char name[300]; long long off; };

/* syscall direto: nr = SYS_getdents64 ou SYS_getdents. Devolve n de chamadas, ou -errno (da primeira falha). */
static int list_raw(const char *path, long nr, size_t bufsz, struct ent *ents, int *nents)
{
	int fd = open(path, O_RDONLY | O_DIRECTORY);
	char *buf = malloc(bufsz ? bufsz : 1);
	int calls = 0, n = 0;
	if (fd < 0) { free(buf); return -errno; }
	for (;;) {
		long r = syscall(nr, fd, buf, (unsigned int)bufsz);
		calls++;
		if (r < 0) { int e = errno; close(fd); free(buf); *nents = n; return -e; }
		if (r == 0) break;
		for (long pos = 0; pos < r;) {
			if (nr == SYS_getdents64) {
				struct { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; } *d = (void *)(buf + pos);
				if (n < 512) { snprintf(ents[n].name, sizeof ents[n].name, "%s", d->name); ents[n].off = d->off; n++; }
				pos += d->reclen;
			} else {
				struct { unsigned long ino; unsigned long off; unsigned short reclen; char name[]; } *d = (void *)(buf + pos);
				if (n < 512) { snprintf(ents[n].name, sizeof ents[n].name, "%s", d->name); ents[n].off = (long long)d->off; n++; }
				pos += d->reclen;
			}
		}
	}
	close(fd); free(buf);
	*nents = n;
	return calls;
}

static void ents_join(struct ent *e, int n, char *out, size_t sz)
{
	char *v[512];
	for (int i = 0; i < n; i++) v[i] = e[i].name;
	join_sorted(v, n, out, sz);
}

static int wparam(const char *name, const char *val)
{
	char p[160];
	snprintf(p, sizeof p, PARAMS "%s", name);
	int fd = open(p, O_WRONLY);
	if (fd < 0) return -errno;
	ssize_t r = write(fd, val, strlen(val));
	int e = errno;
	close(fd);
	return r < 0 ? -e : 0;
}
static void rparam(const char *name, char *out, size_t sz)
{
	char p[160];
	snprintf(p, sizeof p, PARAMS "%s", name);
	int fd = open(p, O_RDONLY);
	out[0] = 0;
	if (fd < 0) { snprintf(out, sz, "ERRO:%s", strerror(errno)); return; }
	ssize_t r = read(fd, out, sz - 1);
	close(fd);
	if (r < 0) r = 0;
	out[r] = 0;
	while (r > 0 && out[r - 1] == '\n') out[--r] = 0;
}

/* roda um comando e captura stdout (+stderr). */
static int run_capture(char *const argv[], char *out, size_t sz, int (*pre)(void))
{
	int p[2];
	pipe(p);
	pid_t pid = fork();
	if (pid == 0) {
		if (pre && pre()) _exit(99);
		dup2(p[1], 1); dup2(p[1], 2); close(p[0]); close(p[1]);
		execv(argv[0], argv);
		_exit(127);
	}
	close(p[1]);
	size_t n = 0; ssize_t r;
	while ((r = read(p[0], out + n, sz - 1 - n)) > 0) n += r;
	out[n] = 0; close(p[0]);
	int st; waitpid(pid, &st, 0);
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
/* "a\nb\nc\n" -> "a|b|c" ordenado */
static void lines_join(char *txt, char *out, size_t sz)
{
	char *v[512]; int n = 0;
	for (char *s = strtok(txt, "\n"); s && n < 512; s = strtok(NULL, "\n")) v[n++] = s;
	join_sorted(v, n, out, sz);
}

/* todo nome de 'got' (separado por |) esta em 'allowed'? */
static int subset(const char *got, const char *allowed)
{
	char c[4096]; snprintf(c, sizeof c, "%s", got);
	for (char *s = strtok(c, "|"); s; s = strtok(NULL, "|")) {
		char pat[600]; snprintf(pat, sizeof pat, "|%s|", s);
		char al[4200]; snprintf(al, sizeof al, "|%s|", allowed);
		if (!strstr(al, pat)) return 0;
	}
	return 1;
}

static void mkd(const char *p) { mkdir(p, 0755); }
static void mkf(const char *p) { int fd = open(p, O_CREAT | O_WRONLY, 0644); if (fd >= 0) { write(fd, "x\n", 2); close(fd); } }

/* ------------------------------------------------------------------ ferramentas (argv[0] = /bin/pt) */
static int helper(int argc, char **argv)
{
	if (argc < 3) return 2;
	if (!strcmp(argv[1], "ls")) {
		DIR *d = opendir(argv[2]); if (!d) { perror(argv[2]); return 1; }
		struct dirent *e; while ((e = readdir(d))) puts(e->d_name);
		closedir(d); return 0;
	}
	if (!strcmp(argv[1], "scandir")) {
		struct dirent **l; int n = scandir(argv[2], &l, NULL, alphasort);
		if (n < 0) { perror(argv[2]); return 1; }
		for (int i = 0; i < n; i++) puts(l[i]->d_name);
		return 0;
	}
	if (!strcmp(argv[1], "glob")) {
		glob_t g; int r = glob(argv[2], 0, NULL, &g);
		if (r) { printf("(glob: sem resultado, r=%d)\n", r); return 1; }
		for (size_t i = 0; i < g.gl_pathc; i++) puts(g.gl_pathv[i]);
		return 0;
	}
	if (!strcmp(argv[1], "find")) {   /* fts: raiz + um nivel */
		char *paths[] = { argv[2], NULL };
		FTS *t = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR | FTS_XDEV, NULL);
		FTSENT *e;
		if (!t) { perror("fts_open"); return 1; }
		while ((e = fts_read(t))) {
			if (e->fts_info == FTS_D || e->fts_info == FTS_F || e->fts_info == FTS_SL || e->fts_info == FTS_SLNONE ||
			    e->fts_info == FTS_DEFAULT) {
				if (e->fts_level <= 1) puts(e->fts_path);
				if (e->fts_level >= 1 && e->fts_info == FTS_D) fts_set(t, e, FTS_SKIP);
			}
		}
		fts_close(t); return 0;
	}
	return 2;
}

/* ------------------------------------------------------------------ testes */
static int drop_to_1000(void) { return setgid(1000) || setuid(1000); }

static void all_views(const char *label, const char *want)
{
	char got[2048]; struct ent e[512]; int n;
	list_libc("/", got, sizeof got);
	ok(!strcmp(got, want), "%s: readdir(libc) = [%s]", label, got);
	list_raw("/", SYS_getdents64, 4096, e, &n); ents_join(e, n, got, sizeof got);
	ok(!strcmp(got, want), "%s: getdents64 = [%s]", label, got);
	list_raw("/", SYS_getdents, 4096, e, &n); ents_join(e, n, got, sizeof got);
	ok(!strcmp(got, want), "%s: getdents (legado) = [%s]", label, got);
}

int main(int argc, char **argv)
{
	if (strstr(argv[0], "/pt")) return helper(argc, argv);

	char got[4096], tmp[4096], want_full[4096];
	struct ent e[512]; int n;

	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	setvbuf(stdout, NULL, _IOLBF, 0);

	int off_mode = 0;
	{
		char cl[1024] = ""; int fd = open("/proc/cmdline", O_RDONLY);
		if (fd >= 0) { ssize_t r = read(fd, cl, sizeof cl - 1); if (r > 0) cl[r] = 0; close(fd); }
		off_mode = strstr(cl, "pristine_roothide.off=1") != NULL;
		printf("INFO  cmdline: %s", cl);
	}

	/* arvore de teste: entradas escondidas ficam INTERCALADAS com as visiveis */
	mkd("/etc"); mkd("/System"); mkd("/nix"); mkd("/Users"); mkd("/var"); mkd("/Program Files"); mkd("/run");
	mkd("/tmp"); mkd("/root"); mkd("/lost+found"); mkd("/.snapshots"); mkd("/boot"); mkd("/bin_real"); mkd("/mnt");
	mkd("/usr"); mkd("/usr/bin"); mkf("/swapfile");
	symlink("Users", "/home");
	mkf("/etc/passwd"); mkf("/etc/hosts");
	mkd("/System/Boot"); mkd("/System/Library"); mkd("/Users/alice");

	list_libc("/", want_full, sizeof want_full);
	printf("INFO  raiz inteira (sem filtro): [%s]\n", want_full);

	char v[256];
	rparam("enabled", v, sizeof v);
	ok(!strcmp(v, "N"), "estado inicial: enabled=%s", v);

	if (off_mode) {
		printf("INFO  ---- modo recuperacao: pristine_roothide.off=1 ----\n");
		rparam("off", v, sizeof v);
		ok(!strcmp(v, "Y"), "off=%s", v);
		wparam("path", "/"); wparam("visible", "System/Users/Program Files");
		int r = wparam("enabled", "1");
		ok(r == -EPERM, "armar com off=1 recusado com EPERM (r=%d)", r);
		rparam("enabled", v, sizeof v);
		ok(!strcmp(v, "N"), "continua desarmado: enabled=%s", v);
		list_libc("/", got, sizeof got);
		ok(!strcmp(got, want_full), "raiz completa visivel com off=1");
		goto fim;
	}

	/* ---- T1: desarmado = sem efeito */
	all_views("desarmado", want_full);

	/* ---- T2: validacao antes de armar */
	ok(wparam("enabled", "1") == -EINVAL, "armar sem 'visible' => EINVAL");
	ok(wparam("visible", "System/Users/Program Files") == 0, "grava visible");
	ok(wparam("path", "/nao-existe") == 0, "grava path (so guarda; nada resolvido ainda)");
	ok(wparam("enabled", "1") == -ENOENT, "armar com path inexistente => ENOENT");
	ok(wparam("path", "/etc/passwd") == 0, "path = arquivo");
	ok(wparam("enabled", "1") == -ENOTDIR, "armar com path que nao e diretorio => ENOTDIR");
	rparam("enabled", v, sizeof v);
	ok(!strcmp(v, "N"), "apos falhas continua desarmado: enabled=%s", v);
	all_views("apos falhas", want_full);
	ok(wparam("enabled", "zzz") == -EINVAL, "enabled=lixo => EINVAL");

	/* ---- T3: armar */
	ok(wparam("path", "/") == 0, "path = /");
	ok(wparam("enabled", "1") == 0, "armar");
	rparam("enabled", v, sizeof v);
	ok(!strcmp(v, "Y"), "enabled=%s", v);
	const char *want = ".|..|Program Files|System|Users";
	char want_sorted[256];
	{ char *w[] = { ".", "..", "Program Files", "System", "Users" }; join_sorted(w, 5, want_sorted, sizeof want_sorted); want = want_sorted; }
	all_views("armado", want);

	/* ---- T4: buscas por caminho continuam funcionando (esconder nao e bloquear) */
	{
		struct stat st;
		ok(stat("/nix", &st) == 0 && S_ISDIR(st.st_mode), "stat /nix funciona");
		ok(stat("/lost+found", &st) == 0, "stat /lost+found funciona");
		ok(stat("/swapfile", &st) == 0 && S_ISREG(st.st_mode), "stat /swapfile funciona");
		char lnk[64] = ""; ssize_t r = readlink("/home", lnk, sizeof lnk - 1); if (r > 0) lnk[r] = 0;
		ok(r > 0 && !strcmp(lnk, "Users"), "readlink /home = %s", lnk);
		int fd = open("/etc/passwd", O_RDONLY); char b[8] = ""; if (fd >= 0) { read(fd, b, 2); close(fd); }
		ok(fd >= 0 && b[0] == 'x', "open /etc/passwd funciona");
		ok(chdir("/etc") == 0 && chdir("/") == 0, "chdir /etc e / funcionam");
		ok(access("/.snapshots", F_OK) == 0, "access /.snapshots funciona");
	}

	/* ---- T5: outros diretorios NAO sao afetados */
	list_libc("/etc", got, sizeof got);   ok(!strcmp(got, "..|.|hosts|passwd") || !strcmp(got, ".|..|hosts|passwd"), "/etc completo [%s]", got);
	list_libc("/System", got, sizeof got); ok(strstr(got, "Boot") && strstr(got, "Library"), "/System completo [%s]", got);
	list_libc("/usr", got, sizeof got);    ok(strstr(got, "bin") != NULL, "/usr completo [%s]", got);
	list_libc("/proc", got, sizeof got);   ok(strstr(got, "self") && strstr(got, "cmdline"), "/proc completo (grande)");
	list_libc("/sys", got, sizeof got);    ok(strstr(got, "module") && strstr(got, "kernel"), "/sys completo");

	/* ---- T6: leituras em pedacos (limites de buffer entre entradas escondidas e visiveis) */
	{
		int bad = 0, einval_ok = 1, leak = 0, partial_ok = 1;
		for (size_t sz = 1; sz <= 200; sz++) {
			for (int k = 0; k < 2; k++) {
				long nr = k ? SYS_getdents : SYS_getdents64;
				int r = list_raw("/", nr, sz, e, &n);
				ents_join(e, n, got, sizeof got);
				if (sz < 24) { if (r != -EINVAL || n) einval_ok = 0; continue; }       /* nem '.' cabe */
				if (sz < 40) {                                                            /* 'Program Files' (40 bytes) nao cabe: EINVAL, como sem filtro */
					if (r != -EINVAL) partial_ok = 0;
					if (!subset(got, want)) { leak++; printf("INFO  vazou com tamanho %zu: [%s]\n", sz, got); }
					continue;
				}
				if (r < 0 || strcmp(got, want)) { bad++; printf("INFO  tamanho %zu %s: r=%d [%s]\n", sz, k ? "getdents" : "getdents64", r, got); }
			}
		}
		ok(einval_ok, "buffer < 24 bytes => EINVAL sem entrada nenhuma (igual ao kernel sem filtro)");
		ok(partial_ok && leak == 0, "buffer 24..39: EINVAL ao chegar em 'Program Files' (40 bytes) e nenhum nome escondido vaza (%d vazamentos)", leak);
		ok(bad == 0, "buffer 40..200 (getdents e getdents64): sempre exatamente a mesma lista (%d divergencias)", bad);
	}

	/* ---- T7: cookies d_off continuam coerentes: retomar de qualquer entrada devolve o resto certo */
	{
		int calls = list_raw("/", SYS_getdents64, 64, e, &n);
		int bad = 0;
		for (int k = 0; k < n; k++) {
			int fd = open("/", O_RDONLY | O_DIRECTORY);
			char *buf = malloc(4096); char rest[2048] = "";
			lseek(fd, e[k].off, SEEK_SET);
			long r = syscall(SYS_getdents64, fd, buf, 4096);
			char *v2[64]; int m = 0;
			for (long pos = 0; r > 0 && pos < r;) { struct { uint64_t i; int64_t o; unsigned short l; unsigned char t; char nm[]; } *d = (void *)(buf + pos); v2[m++] = strdup(d->nm); pos += d->l; }
			char exp[2048] = "";
			char *v3[64]; int m3 = 0; for (int j = k + 1; j < n; j++) v3[m3++] = e[j].name;
			char a[2048], b[2048]; join_sorted(v2, m, a, sizeof a); join_sorted(v3, m3, b, sizeof b); (void)rest; (void)exp;
			if (strcmp(a, b)) { bad++; printf("INFO  retomar apos '%s' (d_off=%lld): obtido [%s] esperado [%s]\n", e[k].name, e[k].off, a, b); }
			for (int j = 0; j < m; j++) free(v2[j]);
			free(buf); close(fd);
		}
		ok(calls > 1 && bad == 0, "seek para o d_off de cada entrada retoma certo (%d entradas, %d chamadas, %d erros)", n, calls, bad);
		/* rewinddir */
		int fd = open("/", O_RDONLY | O_DIRECTORY); char *buf = malloc(4096);
		long r1 = syscall(SYS_getdents64, fd, buf, 4096); long r2 = syscall(SYS_getdents64, fd, buf, 4096);
		lseek(fd, 0, SEEK_SET); long r3 = syscall(SYS_getdents64, fd, buf, 4096);
		ok(r1 > 0 && r2 == 0 && r3 == r1, "fim de diretorio devolve 0 e rewind repete (%ld,%ld,%ld)", r1, r2, r3);
		close(fd); free(buf);
	}

	/* ---- T8: consumidores "de verdade" (libc: readdir, scandir, glob, fts), cada um em outro processo */
	{
		struct { const char *name; char *argv[4]; const char *want; } cs[] = {
			{ "readdir (como 'ls')", { "/bin/pt", "ls", "/", NULL }, ".|..|Program Files|System|Users" },
			{ "scandir", { "/bin/pt", "scandir", "/", NULL }, ".|..|Program Files|System|Users" },
			{ "glob('/*') (como o shell)", { "/bin/pt", "glob", "/*", NULL }, "/Program Files|/System|/Users" },
			{ "fts (como 'find /')", { "/bin/pt", "find", "/", NULL }, "/|/Program Files|/System|/Users" },
		};
		for (size_t i = 0; i < sizeof cs / sizeof *cs; i++) {
			char o[4096], j[4096];
			run_capture(cs[i].argv, o, sizeof o, NULL); lines_join(o, j, sizeof j);
			char ws[512]; { char *w[16]; int m = 0; char c[512]; snprintf(c, sizeof c, "%s", cs[i].want); for (char *s = strtok(c, "|"); s; s = strtok(NULL, "|")) w[m++] = s; join_sorted(w, m, ws, sizeof ws); }
			ok(!strcmp(j, ws), "%s: [%s]", cs[i].name, j);
		}
		/* o shell do busybox (ash): glob e conclusao por prefixo */
		char o[1024];
		char *sh1[] = { "/bin/busybox", "sh", "-c", "echo /*", NULL };
		run_capture(sh1, o, sizeof o, NULL);
		{ int same = !strcmp(o, "/Program Files /System /Users\n"); o[strcspn(o, "\n")] = 0; ok(same, "shell: echo /* = %s", o); }
		char *sh2[] = { "/bin/busybox", "sh", "-c", "echo /n* /e* /v* /.s*", NULL };
		run_capture(sh2, o, sizeof o, NULL);
		{ int same = !strcmp(o, "/n* /e* /v* /.s*\n"); o[strcspn(o, "\n")] = 0; ok(same, "shell: completar por prefixo nao acha escondidos = %s", o); }
		char *sh3[] = { "/bin/busybox", "sh", "-c", "cd /nix && echo entrou && cd /etc && echo etc-ok", NULL };
		run_capture(sh3, o, sizeof o, NULL);
		ok(!strcmp(o, "entrou\netc-ok\n"), "shell: 'cd /nix' (digitando o caminho) funciona");
	}

	/* ---- T9: as outras formas de chegar na MESMA raiz */
	{
		list_libc("/proc/self/root", got, sizeof got); ok(!strcmp(got, want), "/proc/self/root [%s]", got);
		list_libc("/proc/1/root", got, sizeof got);    ok(!strcmp(got, want), "/proc/1/root [%s]", got);
		list_libc("/.", got, sizeof got);              ok(!strcmp(got, want), "'/.' [%s]", got);
		list_libc("/System/..", got, sizeof got);      ok(!strcmp(got, want), "'/System/..' [%s]", got);
		int fd = open("/", O_RDONLY | O_DIRECTORY); DIR *d = fdopendir(fd); int cnt = 0; struct dirent *de;
		while (d && (de = readdir(d))) cnt++;
		ok(cnt == 5, "fdopendir(open('/')) = %d entradas", cnt); if (d) closedir(d);

		/* outro namespace de montagem */
		pid_t p = fork();
		if (p == 0) {
			if (unshare(CLONE_NEWNS)) _exit(77);
			list_libc("/", got, sizeof got);
			_exit(strcmp(got, want) ? 1 : 0);
		}
		int st; waitpid(p, &st, 0);
		if (WIFEXITED(st) && WEXITSTATUS(st) == 77) skip("novo mount namespace: kernel de teste sem CONFIG_NAMESPACES");
		else ok(WIFEXITED(st) && WEXITSTATUS(st) == 0, "outro mount namespace (unshare) ve a raiz filtrada");

		/* bind mount da raiz em outro lugar */
		if (mount("/", "/mnt", NULL, MS_BIND, NULL) == 0) {
			list_libc("/mnt", got, sizeof got); ok(!strcmp(got, want), "bind mount de '/' em /mnt [%s]", got);
			umount("/mnt");
		} else skip("bind mount de '/': %s (a raiz do initramfs nao aceita)", strerror(errno));

		/* chroot em /System: outra raiz, outro dentry => NAO filtrada */
		p = fork();
		if (p == 0) {
			if (chroot("/System") || chdir("/")) _exit(2);
			list_libc("/", got, sizeof got);
			char *w[] = { ".", "..", "Boot", "Library" }; char ws[256]; join_sorted(w, 4, ws, sizeof ws);
			_exit(strcmp(got, ws) ? 1 : 0);
		}
		waitpid(p, &st, 0);
		ok(WIFEXITED(st) && WEXITSTATUS(st) == 0, "chroot em /System: a raiz do chroot e outra pasta e nao e afetada");
	}

	/* ---- T10: exempt_gid: quem esta no grupo ve a raiz de verdade */
	{
		ok(wparam("exempt_gid", "4242") == 0, "exempt_gid=4242 (com o filtro armado: reaplica)");
		rparam("enabled", v, sizeof v); ok(!strcmp(v, "Y"), "continua armado: %s", v);
		list_libc("/", got, sizeof got); ok(!strcmp(got, want), "root SEM o grupo continua filtrado (root nao e isento) [%s]", got);

		gid_t g[1] = { 4242 };
		ok(setgroups(1, g) == 0, "setgroups({4242})");
		list_libc("/", got, sizeof got); ok(!strcmp(got, want_full), "com o grupo suplementar: raiz de verdade [%s]", got);
		list_raw("/", SYS_getdents64, 4096, e, &n); ents_join(e, n, got, sizeof got);
		ok(!strcmp(got, want_full), "com o grupo: getdents64 tambem");
		ok(setgroups(0, NULL) == 0, "setgroups({})");
		list_libc("/", got, sizeof got); ok(!strcmp(got, want), "sem o grupo: filtrada de novo");

		setfsgid(4242);
		list_libc("/", got, sizeof got); ok(!strcmp(got, want_full), "fsgid = grupo isento: raiz de verdade");
		setfsgid(0);
		list_libc("/", got, sizeof got); ok(!strcmp(got, want), "fsgid de volta: filtrada");

		/* a isencao e herdada por filhos (e o que faz o 'backup' rodar sob o grupo) */
		setgroups(1, g);
		char o[4096], j[4096]; char *a[] = { "/bin/pt", "ls", "/", NULL };
		run_capture(a, o, sizeof o, NULL); lines_join(o, j, sizeof j);
		ok(!strcmp(j, want_full), "processo filho herda o grupo isento [%s]", j);
		setgroups(0, NULL);

		ok(wparam("exempt_gid", "abc") == -EINVAL, "exempt_gid=abc => EINVAL");
		ok(wparam("exempt_gid", "-7") == -EINVAL, "exempt_gid=-7 => EINVAL");
		ok(wparam("exempt_gid", "-1") == 0, "exempt_gid=-1 (ninguem isento)");
	}

	/* ---- T11: usuario comum */
	{
		pid_t p = fork();
		if (p == 0) {
			if (drop_to_1000()) _exit(2);
			list_libc("/", got, sizeof got);
			int w = wparam("enabled", "0");
			_exit((strcmp(got, want) ? 1 : 0) | (w == -EACCES ? 0 : 4));
		}
		int st; waitpid(p, &st, 0);
		ok(WIFEXITED(st) && WEXITSTATUS(st) == 0, "uid 1000: ve a raiz filtrada e NAO consegue desarmar (EACCES)  [status=%d]", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
	}

	/* ---- T12: reconfigurar com o filtro armado, e voltar atras se falhar */
	{
		ok(wparam("visible", "System/Users/Program Files/nix") == 0, "visible += nix (aplica na hora)");
		list_libc("/", got, sizeof got);
		char *w[] = { ".", "..", "Program Files", "System", "Users", "nix" }; char ws[256]; join_sorted(w, 6, ws, sizeof ws);
		ok(!strcmp(got, ws), "agora 'nix' aparece [%s]", got);

		struct { const char *val; int err; const char *why; } bad[] = {
			{ "\n", -EINVAL, "lista vazia" }, { "System//Users", -EINVAL, "nome vazio no meio" }, { "/System", -EINVAL, "comecando com /" },
			{ "System/..", -EINVAL, "'..' como nome" }, { "System/.", -EINVAL, "'.' como nome" },
		};
		for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
			int r = wparam("visible", bad[i].val);
			list_libc("/", got, sizeof got);
			char cur[512]; rparam("visible", cur, sizeof cur);
			ok(r == bad[i].err && !strcmp(got, ws) && !strcmp(cur, "System/Users/Program Files/nix"),
			   "visible invalido (%s) => %d e o estado anterior fica intacto", bad[i].why, r);
		}
		char many[2048] = ""; for (int i = 0; i < 40; i++) { char t[16]; snprintf(t, sizeof t, "n%d/", i); strcat(many, t); }
		int r = wparam("visible", many); ok(r == -E2BIG, "mais de 32 nomes => E2BIG (r=%d)", r);
		char longn[400]; memset(longn, 'a', 300); longn[300] = 0;
		r = wparam("visible", longn); ok(r == -EINVAL, "nome maior que 255 => EINVAL (r=%d)", r);

		r = wparam("path", "/nao-existe-2");
		rparam("path", got, sizeof got);
		ok(r == -ENOENT && !strcmp(got, "/"), "path invalido com o filtro armado => ENOENT e path continua '/' [%s]", got);
		list_libc("/", got, sizeof got); ok(!strcmp(got, ws), "e a raiz continua filtrada");

		/* trocar o alvo: agora o filtro vale para /System, e a raiz fica inteira */
		ok(wparam("visible", "Boot") == 0 && wparam("path", "/System") == 0, "alvo = /System, visible = Boot");
		list_libc("/", got, sizeof got); ok(!strcmp(got, want_full), "raiz nao e mais o alvo: aparece inteira");
		list_libc("/System", got, sizeof got);
		{ char *x[] = { ".", "..", "Boot" }; char xs[128]; join_sorted(x, 3, xs, sizeof xs); ok(!strcmp(got, xs), "/System agora filtrada [%s]", got); }
		ok(wparam("path", "/") == 0 && wparam("visible", "System/Users/Program Files") == 0, "volta ao normal");
		list_libc("/", got, sizeof got); ok(!strcmp(got, want), "raiz filtrada de novo");
	}

	/* ---- T13: reler o alvo (soft-reboot) e desarmar/rearmar */
	{
		ok(wparam("enabled", "1") == 0, "enabled=1 com o filtro ja armado = re-resolve, sem erro");
		list_libc("/", got, sizeof got); ok(!strcmp(got, want), "segue filtrado");
		ok(wparam("enabled", "0") == 0, "desarmar");
		rparam("enabled", v, sizeof v); ok(!strcmp(v, "N"), "enabled=%s", v);
		all_views("desarmado de novo", want_full);
		ok(wparam("enabled", "0") == 0, "desarmar duas vezes nao e erro");
		ok(wparam("enabled", "1") == 0, "rearmar");
		all_views("rearmado", want);
	}

	/* ---- T14: liga/desliga e reescreve enquanto outro processo lista sem parar */
	{
		char want_nix[256]; { char *w[] = { ".", "..", "Program Files", "System", "Users", "nix" }; join_sorted(w, 6, want_nix, sizeof want_nix); }
		pid_t p = fork();
		if (p == 0) {
			int bad = 0;
			for (int i = 0; i < 400; i++) {
				list_raw("/", SYS_getdents64, 4096, e, &n); ents_join(e, n, got, sizeof got);
				/* ou a lista inteira, ou uma das filtradas: nunca um pedaco */
				if (strcmp(got, want_full) && strcmp(got, want) && strcmp(got, want_nix)) bad++;
			}
			_exit(bad ? 1 : 0);
		}
		for (int i = 0; i < 300; i++) {
			wparam("enabled", (i & 1) ? "1" : "0");
			wparam("visible", (i & 2) ? "System/Users/Program Files/nix" : "System/Users/Program Files");
		}
		int st; waitpid(p, &st, 0);
		ok(WIFEXITED(st) && WEXITSTATUS(st) == 0, "300 trocas de estado com um leitor concorrente: nenhuma lista truncada ou estranha");
		wparam("visible", "System/Users/Program Files"); wparam("enabled", "1");
	}

	/* ---- T15: contadores */
	rparam("stats", got, sizeof got);
	{
		long c = 0, en = 0; sscanf(got, "calls=%ld entries=%ld", &c, &en);
		ok(c > 50 && en > 50, "stats: %s", got);
	}
	rparam("off", v, sizeof v); ok(!strcmp(v, "N"), "off=%s (sem a opcao na linha de comando)", v);
	{
		char b[128]; rparam("visible", b, sizeof b); printf("INFO  visible final = [%s]\n", b);
		rparam("path", b, sizeof b); printf("INFO  path final = [%s]\n", b);
	}

fim:
	printf("SUMMARY pass=%d fail=%d skip=%d\n", npass, nfail, nskip);
	fflush(stdout);
	sync();
	reboot(RB_POWER_OFF);
	for (;;) pause();
}
