#ifndef __LIUQIN_SEPOL_OPS_H
#define __LIUQIN_SEPOL_OPS_H

#include <linux/types.h>

#include "ss/policydb.h"

struct selinux_policy *lqs_dup_sepolicy(struct selinux_policy *old_pol);

void lqs_destroy_sepolicy(struct selinux_policy *orig);

// Operation on types
bool lqs_type(struct policydb *db, const char *name, const char *attr);
bool lqs_attribute(struct policydb *db, const char *name);
bool lqs_permissive(struct policydb *db, const char *type);
bool lqs_enforce(struct policydb *db, const char *type);
bool lqs_typeattribute(struct policydb *db, const char *type, const char *attr);
bool lqs_exists(struct policydb *db, const char *type);

// Return 1 when the type value is from the initial policy, 0 when it is not, and -1 when metadata is unavailable
int lqs_type_is_original(struct policydb *db, u32 policy_generation, u32 type_value);
bool lqs_set_original_types(struct policydb *db, struct policydb *orig_db, u32 policy_generation);
bool lqs_advance_original_types(struct policydb *db, struct policydb *old_db, u32 old_policy_generation,
                                u32 policy_generation);

// Access vector rules
bool lqs_allow(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *perm);
bool lqs_deny(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *perm);
bool lqs_auditallow(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *perm);
bool lqs_dontaudit(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *perm);

// Extended permissions access vector rules
bool lqs_allowxperm(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *range);
bool lqs_auditallowxperm(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *range);
bool lqs_dontauditxperm(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *range);

// Type rules
bool lqs_type_transition(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *def,
                         const char *obj);
bool lqs_type_change(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *def);
bool lqs_type_member(struct policydb *db, const char *src, const char *tgt, const char *cls, const char *def);

// File system labeling
bool lqs_genfscon(struct policydb *db, const char *fs_name, const char *path, const char *ctx);

#endif

void liuqin_apply_init_sepolicy(struct policydb *db);
