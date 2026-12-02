// SPDX-License-Identifier: GPL-2.0
#include <stdio.h>
#include <sepol/policydb.h>
#include <sepol/kernel_to_cil.h>

int main(int argc, char **argv)
{
	sepol_policydb_t *policy = NULL;
	sepol_policy_file_t *file = NULL;
	FILE *in;
	int rc = 1;

	if (argc != 2 || !(in = fopen(argv[1], "rb")))
		return 1;
	if (sepol_policydb_create(&policy) || sepol_policy_file_create(&file))
		goto out;
	sepol_policy_file_set_fp(file, in);
	rc = sepol_policydb_read(policy, file) ||
		sepol_kernel_policydb_to_cil(stdout, &policy->p) || fflush(stdout);
out:
	sepol_policy_file_free(file);
	sepol_policydb_free(policy);
	fclose(in);
	return rc;
}
