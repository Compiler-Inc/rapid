/* Included in front of the sources of one/: where tests/one/abi/fixture.c has a function of the same name, it wins. */
#include "em.h"
#include "gate_expected.h"
#include "one_abi.h"
#include "sym.h"

#pragma weak dcl_sig
#pragma weak dcl_known
#pragma weak dcl_find_conformance
#pragma weak sym_conditions
#pragma weak dcl_find_type
#pragma weak dcl_requirements
#pragma weak ty_builtin
#pragma weak ty_param
#pragma weak ty_nominal
#pragma weak ty_is_class
#pragma weak ty_reduce
#pragma weak ty_subst
#pragma weak ty_substs
#pragma weak ty_substs_identity
#pragma weak ty_nominal_substs
#pragma weak tl_info
#pragma weak tl_enum
#pragma weak tl_parts
#pragma weak tl_field_offset
#pragma weak ir_sig_subst
#pragma weak ty_superclass
#pragma weak ty_pack_expansion
#pragma weak ty_integer
#pragma weak ty_pack
#pragma weak ty_tuple
#pragma weak ty_metatype_as
#pragma weak ty_metatype
#pragma weak ty_assoc
#pragma weak ty_dynamic_self
#pragma weak dcl_foreign
#pragma weak dcl_nominal
#pragma weak dcl_overridden
#pragma weak dcl_reach
#pragma weak ty_conforms
#pragma weak sym_rt_decl
#pragma weak sym_method_descriptor
#pragma weak sym_dispatch_thunk
#pragma weak sym_link_data
#pragma weak sym_link
#pragma weak tl_sig_of
#pragma weak em_metadata
#pragma weak em_witness_table
#pragma weak gate_library_symbol
