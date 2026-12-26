"""Two network namespaces, "sl_world" and "sl_maker", with a virtual cable between them. Needs Linux and root."""

import subprocess

ADDRESSES = {"world": "10.77.0.1", "maker": "10.77.0.2"}


def command(line):
    subprocess.run(line.split(), check=True, stdout=subprocess.DEVNULL)


class Cable:
    def __enter__(self):
        self.__exit__()
        for program in ADDRESSES:
            command(f"ip netns add sl_{program}")
        command("ip link add cable netns sl_world type veth peer name cable netns sl_maker")
        for program, address in ADDRESSES.items():
            command(f"ip -n sl_{program} addr add {address}/24 dev cable")
            command(f"ip -n sl_{program} link set cable up")
            command(f"ip -n sl_{program} link set lo up")
        return self

    def __exit__(self, *_):
        for program in ADDRESSES:
            subprocess.run(["ip", "netns", "del", f"sl_{program}"], stderr=subprocess.DEVNULL, check=False)

    def finish_checksums(self):
        """AF_XDP needs them. Usually the sender leaves them to the network card, but a virtual cable has none."""
        command("ip netns exec sl_world ethtool -K cable tx off")

    def allow_busy_polling(self):
        """The kernel can only poll a cable that collects its packets, which it does for GRO or a filter."""
        command("ip netns exec sl_maker ethtool -K cable gro on")


def inside(program):
    """What a command line starts with, so that the program runs in its namespace."""
    return ["ip", "netns", "exec", f"sl_{program}"]


def settings(program):
    return [f"live.interface={ADDRESSES[program]}", f"live.order_address={ADDRESSES['world']}"]
