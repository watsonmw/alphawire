## SSH Transport tests

On Linux with a release Meson build and Paramiko installed, run from the
repository root. The mock server binds an ephemeral loopback port and uses
dummy credentials. It covers pin rejection before login, login failure,
second-channel refusal, fragmented packets, idle event polls, a buffered
event during a transfer, connection loss, timeout and reconnect.

```sh
cc -Isrc -DM_THREADING -DM_PTHREADS -DM_USE_STDLIB tests/aw-ip-discovery.c \
  -Lbuild-meson-ssh -Wl,-rpath,"$PWD/build-meson-ssh" -lalphawire -o /tmp/aw-discovery
/tmp/aw-discovery
cc -Isrc -DM_THREADING -DM_PTHREADS -DM_USE_STDLIB tests/aw-ip-ssh.c \
  -Lbuild-meson-ssh -Wl,-rpath,"$PWD/build-meson-ssh" -lalphawire -o /tmp/aw-ip-ssh
python tests/ssh-camera.py /tmp/aw-ip-ssh
```
