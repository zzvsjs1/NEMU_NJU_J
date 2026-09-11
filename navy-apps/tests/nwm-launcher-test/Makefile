NAME = nwm-launcher-test
SRCS = main.cpp wm.cpp window.cpp events.cpp

# Compile the real window manager with this test's entry point. Keeping its
# sources in place ensures the regression exercises the interactive handlers.
VPATH += $(NAVY_HOME)/apps/nwm/src
INC_PATH += $(NAVY_HOME)/apps/nwm/include
LIBS += libndl libbdf

include $(NAVY_HOME)/Makefile
