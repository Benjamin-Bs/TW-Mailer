CXX = g++
CXXFLAGS = -std=c++17 -Wall -Wextra
LDLIBS = -lldap -llber

TARGETS = twmailer-server twmailer-client

.PHONY: all clean

all: $(TARGETS)

twmailer-server: twmailer-server.cpp
	$(CXX) $(CXXFLAGS) twmailer-server.cpp -o twmailer-server $(LDLIBS)

twmailer-client: twmailer-client.cpp
	$(CXX) $(CXXFLAGS) twmailer-client.cpp -o twmailer-client

clean:
	rm -f $(TARGETS) *.o
	