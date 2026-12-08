/* Test helper: a sequencer client "odm-test-src" with one readable port
 * "src". Waits until someone subscribes, sends the given CC on channel 1 to
 * its subscribers, then lingers for linger_ms and exits (port disappears).
 *
 *   seqsrc <controller> <value> <linger_ms>
 */
#include <alsa/asoundlib.h>
#include <poll.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	if (argc < 4)
		return 2;
	snd_seq_t *seq;
	if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, 0) < 0)
		return 1;
	snd_seq_set_client_name(seq, "odm-test-src");
	int port = snd_seq_create_simple_port(seq, "src", SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
					      SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
	snd_seq_port_info_t *pi;
	snd_seq_port_info_alloca(&pi);
	for (int i = 0; i < 200; i++) { /* up to 2 s for the plugin to subscribe */
		snd_seq_get_port_info(seq, port, pi);
		if (snd_seq_port_info_get_read_use(pi) > 0)
			break;
		poll(NULL, 0, 10);
	}
	snd_seq_event_t ev;
	snd_seq_ev_clear(&ev);
	snd_seq_ev_set_source(&ev, port);
	snd_seq_ev_set_subs(&ev);
	snd_seq_ev_set_direct(&ev);
	snd_seq_ev_set_controller(&ev, 0, atoi(argv[1]), atoi(argv[2]));
	snd_seq_event_output_direct(seq, &ev);
	poll(NULL, 0, atoi(argv[3]));
	snd_seq_close(seq);
	return 0;
}
