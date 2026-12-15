#include "stdafx.h"
#include "state_arguments_functions.h"

namespace award_system
{
	//definitions of static members of functions_cf

#ifdef __clang__ // explicit specialisations; {} makes them definitions
	template <> ge_function<float> functions_cf<float>::ge_function{};
	template <> le_function<float> functions_cf<float>::le_function{};

	template <> ge_function<u32> functions_cf<u32>::ge_function{};
	template <> le_function<u32> functions_cf<u32>::le_function{};
#else
	ge_function<float> functions_cf<float>::ge_function;
	le_function<float> functions_cf<float>::le_function;

	ge_function<u32> functions_cf<u32>::ge_function;
	le_function<u32> functions_cf<u32>::le_function;
#endif
} //namespace award_system
