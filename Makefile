CC = gcc
CFLAGS = -Wall -Wextra -O2 -g -I. -pthread
LDLIBS = -lm -pthread

SRV_SRCS = app/server_main.c transport/tcp_ctrl.c transport/udp_media.c io/wav_reader.c
CLI_SRCS = app/client_main.c transport/tcp_ctrl.c transport/udp_media.c buffer/jitter_buffer.c io/alsa_player.c

all: server client

server: $(SRV_SRCS)
	$(CC) $(CFLAGS) -o $@ $(SRV_SRCS) $(LDLIBS)

client: $(CLI_SRCS)
	$(CC) $(CFLAGS) -o $@ $(CLI_SRCS) $(LDLIBS) -lasound

clean:
	rm -f server client test_audio.wav received_out.wav
