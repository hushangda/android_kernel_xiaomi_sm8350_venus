/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Offline split-BTF and layout inspection. Never calls btf__load_into_kernel().
 *
 * Build against the SAME kernel tree's libbpf, for example from its root:
 * cc -O2 -Wall -Wextra -Itools/lib/bpf -Itools/include -Itools/include/uapi \
 *   scripts/verify_venus_sukisu_btf.c \
 *   "$OUT/tools/bpf/resolve_btfids/libbpf/libbpf.a" -lelf -lz \
 *   -o "$REPORT_DIR/verify-venus-sukisu-btf"
 *
 * Usage: verify-venus-sukisu-btf --vmlinux PATH --module PATH
 *        [--type module --type task_struct ...]
 *
 * btf__parse_elf_split() in this tree reads the module's .BTF.base and invokes
 * btf__relocate() against the supplied vmlinux BTF. Success validates BTF
 * relocation, NOT all compiled machine-code offsets or calling conventions.
 * The relocated_module view includes its new target base; it is not a copy
 * of the original compiler's full vmlinux layouts.
 *
 * JSON goes to stdout, libbpf diagnostics to stderr.
 * Exit 0: BTF parsed/relocated and inspection complete.
 * Exit 1: module BTF relocation failed. Exit 2: input/inspection error.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "btf.h"
#include "libbpf.h"

#define MAX_TYPES 512
#define MAX_DEPTH 64
#define MAX_MEMBERS 30000
#define PATH_BYTES 4096

static const char *const defaults[] = {
	"module", "task_struct", "thread_info", "thread_struct", "cred",
	"file", "inode", "path", "dentry", "super_block", "mm_struct",
	"vm_area_struct", "nsproxy", "task_security_struct",
	"cred_security_struct", "file_security_struct", "inode_security_struct"
};

struct walk {
	const struct btf *btf;
	unsigned int emitted;
	unsigned int stack[MAX_DEPTH];
	bool first;
	bool truncated;
};

static bool inspection_error;

static void json_string(const char *text)
{
	const unsigned char *p = (const unsigned char *)(text ? text : "");

	putchar('"');
	for (; *p; p++) {
		switch (*p) {
		case '"': fputs("\\\"", stdout); break;
		case '\\': fputs("\\\\", stdout); break;
		case '\n': fputs("\\n", stdout); break;
		case '\r': fputs("\\r", stdout); break;
		case '\t': fputs("\\t", stdout); break;
		default:
			if (*p < 0x20)
				printf("\\u%04x", *p);
			else
				putchar(*p);
		}
	}
	putchar('"');
}

static const struct btf_type *resolve_composite(struct walk *walk,
					       unsigned int *type_id)
{
	const struct btf_type *type;
	unsigned int i;

	for (i = 0; i < MAX_DEPTH; i++) {
		type = btf__type_by_id(walk->btf, *type_id);
		if (!type)
			return NULL;
		if (!btf_is_mod(type) && !btf_is_typedef(type))
			return type;
		*type_id = type->type;
	}
	walk->truncated = true;
	return NULL;
}

static void emit_member(struct walk *walk, const char *path, uint64_t bit_offset,
			unsigned int bitfield_size, unsigned int type_id)
{
	const struct btf_type *type = btf__type_by_id(walk->btf, type_id);
	long long size = btf__resolve_size(walk->btf, type_id);

	if (!walk->first)
		putchar(',');
	walk->first = false;
	fputs("{\"path\":", stdout);
	json_string(path);
	printf(",\"bit_offset\":%" PRIu64 ",\"bitfield_size\":%u,\"type_id\":%u",
	       bit_offset, bitfield_size, type_id);
	if (type) {
		printf(",\"type_kind\":%u,\"type_name\":", btf_kind(type));
		json_string(btf__name_by_offset(walk->btf, type->name_off));
	}
	fputs(",\"size\":", stdout);
	if (size >= 0)
		printf("%lld", size);
	else
		fputs("null", stdout);
	putchar('}');
	walk->emitted++;
}

static void walk_members(struct walk *walk, unsigned int type_id,
			 const char *prefix, uint64_t base_bits, unsigned int depth)
{
	const struct btf_type *type;
	const struct btf_member *members;
	unsigned int i, resolved = type_id;

	if (depth >= MAX_DEPTH || walk->emitted >= MAX_MEMBERS) {
		walk->truncated = true;
		return;
	}
	type = resolve_composite(walk, &resolved);
	if (!type || !btf_is_composite(type))
		return;
	for (i = 0; i < depth; i++) {
		if (walk->stack[i] == resolved) {
			walk->truncated = true;
			return;
		}
	}
	walk->stack[depth] = resolved;
	members = btf_members(type);
	for (i = 0; i < btf_vlen(type); i++) {
		const char *name = btf__name_by_offset(walk->btf, members[i].name_off);
		char path[PATH_BYTES];
		uint64_t offset = base_bits + btf_member_bit_offset(type, i);
		unsigned int child_id = members[i].type;
		const struct btf_type *child;
		int length;

		if (walk->emitted >= MAX_MEMBERS) {
			walk->truncated = true;
			return;
		}
		if (!name)
			name = "";
		if (*name) {
			length = snprintf(path, sizeof(path), "%s%s%s",
					  prefix, *prefix ? "." : "", name);
			if (length < 0 || (size_t)length >= sizeof(path)) {
				walk->truncated = true;
				continue;
			}
			emit_member(walk, path, offset,
				    btf_member_bitfield_size(type, i), members[i].type);
		} else {
			length = snprintf(path, sizeof(path), "%s", prefix);
			if (length < 0 || (size_t)length >= sizeof(path)) {
				walk->truncated = true;
				continue;
			}
		}
		child = resolve_composite(walk, &child_id);
		/* Follow value members, never pointers. Anonymous records flatten
		 * into the current prefix; named records keep their dotted path.
		 */
		if (child && btf_is_composite(child))
			walk_members(walk, child_id, path, offset, depth + 1);
	}
}

static void emit_candidate(const struct btf *btf, unsigned int id,
			   const struct btf_type *type)
{
	struct walk walk = { .btf = btf, .first = true };

	printf("{\"type_id\":%u,\"kind\":\"%s\",\"size\":%u,\"members\":[",
	       id, btf_is_union(type) ? "union" : "struct", type->size);
	walk_members(&walk, id, "", 0, 0);
	printf("],\"truncated\":%s}", walk.truncated ? "true" : "false");
	if (walk.truncated)
		inspection_error = true;
}

static void emit_view(const struct btf *btf, const char *const *types, size_t count)
{
	size_t index;

	printf("{\"type_count\":%u,\"pointer_size\":%zu,\"structs\":{",
	       btf__type_cnt(btf), btf__pointer_size(btf));
	for (index = 0; index < count; index++) {
		unsigned int id, matches = 0;

		if (index)
			putchar(',');
		json_string(types[index]);
		fputs(":{\"candidates\":[", stdout);
		for (id = 1; id < btf__type_cnt(btf); id++) {
			const struct btf_type *type = btf__type_by_id(btf, id);
			const char *name;

			if (!type || !btf_is_composite(type))
				continue;
			name = btf__name_by_offset(btf, type->name_off);
			if (!name || strcmp(name, types[index]))
				continue;
			if (matches++)
				putchar(',');
			emit_candidate(btf, id, type);
		}
		printf("],\"candidate_count\":%u}", matches);
	}
	fputs("}}", stdout);
}

static int json_error(const char *stage, int error, const char *message)
{
	fputs("{\"format\":\"venus-sukisu-btf-v1\",\"ok\":false,\"stage\":", stdout);
	json_string(stage);
	printf(",\"errno\":%d,\"error\":", error);
	json_string(message ? message : strerror(error));
	fputs("}\n", stdout);
	return 2;
}

int main(int argc, char **argv)
{
	const char *vmlinux_path = NULL, *module_path = NULL;
	const char *types[MAX_TYPES];
	size_t count = 0;
	struct btf *base, *module;
	int i, parse_error = 0, status;
	bool relocation_ok;

	for (i = 1; i < argc; i++) {
		if ((!strcmp(argv[i], "--vmlinux") ||
		     !strcmp(argv[i], "--module") ||
		     !strcmp(argv[i], "--type")) && i + 1 < argc) {
			const char *option = argv[i++];
			if (!strcmp(option, "--vmlinux"))
				vmlinux_path = argv[i];
			else if (!strcmp(option, "--module"))
				module_path = argv[i];
			else {
				size_t previous;

				if (!*argv[i])
					return json_error("arguments", EINVAL, "empty --type name");
				for (previous = 0; previous < count; previous++)
					if (!strcmp(types[previous], argv[i]))
						break;
				if (previous == count) {
					if (count == MAX_TYPES)
						return json_error("arguments", E2BIG, "too many --type arguments");
					types[count++] = argv[i];
				}
			}
		} else {
			return json_error("arguments", EINVAL,
					  "usage: --vmlinux FILE --module FILE [--type NAME ...]");
		}
	}
	if (!vmlinux_path || !module_path)
		return json_error("arguments", EINVAL, "--vmlinux and --module are required");
	if (!count) {
		count = sizeof(defaults) / sizeof(defaults[0]);
		for (i = 0; (size_t)i < count; i++)
			types[i] = defaults[i];
	}
	errno = 0;
	base = btf__parse_elf(vmlinux_path, NULL);
	if (!base)
		return json_error("vmlinux_btf", errno ? errno : EINVAL, NULL);
	errno = 0;
	module = btf__parse_elf_split(module_path, base);
	if (!module)
		parse_error = errno ? errno : EINVAL;
	relocation_ok = module && btf__base_btf(module) == base;
	if (module && !relocation_ok)
		parse_error = EINVAL;

	fputs("{\"format\":\"venus-sukisu-btf-v1\","
	      "\"method\":\"btf__parse_elf_split with target vmlinux base\","
	      "\"relocation_ok\":", stdout);
	fputs(relocation_ok ? "true" : "false", stdout);
	fputs(",\"error\":", stdout);
	if (parse_error)
		json_string(strerror(parse_error));
	else
		fputs("null", stdout);
	printf(",\"errno\":%d,\"vmlinux\":", parse_error);
	emit_view(base, types, count);
	fputs(",\"relocated_module\":", stdout);
	if (module)
		emit_view(module, types, count);
	else
		fputs("null", stdout);
	status = inspection_error ? 2 : (relocation_ok ? 0 : 1);
	printf(",\"inspection_complete\":%s,\"ok\":%s}\n",
	       inspection_error ? "false" : "true", status ? "false" : "true");
	btf__free(module);
	btf__free(base);
	return status;
}
