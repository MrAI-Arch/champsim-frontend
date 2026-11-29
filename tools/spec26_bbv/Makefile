CONFIG_ROOT := $(PIN_ROOT)/source/tools/Config
TOOL_ROOTS := frontend
include $(CONFIG_ROOT)/makefile.config
TOOL_CXXFLAGS := $(filter-out -Wno-dangling-pointer,$(TOOL_CXXFLAGS))
include $(TOOLS_ROOT)/Config/makefile.default.rules
