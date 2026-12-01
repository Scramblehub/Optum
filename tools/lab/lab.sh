#!/usr/bin/env bash
# A local VM for what needs root: the kernel observer (eBPF) and the test company's containers.
# Run as your own user; the only privilege it needs is the kvm group (/dev/kvm). Nothing on the
# desktop changes: no daemon, no capabilities, no sudoers rules. Root exists only inside the VM.
#
#   tools/lab/lab.sh create      download Ubuntu 24.04's cloud image, make the VM's disk and its SSH key
#   tools/lab/lab.sh start       boot it in the background (8 CPUs, 16 GB, SSH on 127.0.0.1:2222 only)
#   tools/lab/lab.sh provision   inside: the HWE kernel (the desktop's 7.x line), build tools, bpftool, Docker
#   tools/lab/lab.sh sync        copy the repo's files in: tracked and new, never git-ignored ones
#                                (testco/secrets, keys and recordings stay on the desktop)
#   tools/lab/lab.sh run CMD...  run a command in the VM's copy of the repo (as root with `sudo`)
#   tools/lab/lab.sh ssh         a shell in the VM
#   tools/lab/lab.sh stop        shut it down
#
# The VM's files: $OPTUM_LAB (default ~/optum-lab). Delete that folder to remove everything.
set -euo pipefail

LAB="${OPTUM_LAB:-$HOME/optum-lab}"
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
IMAGE_URL="https://cloud-images.ubuntu.com/noble/current/noble-server-cloudimg-amd64.img"
PORT=2222
SSH=(ssh -i "$LAB/id_lab" -p "$PORT" -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$LAB/known_hosts"
     -o ConnectTimeout=5 -o LogLevel=ERROR lab@127.0.0.1)

running() { [[ -f "$LAB/vm.pid" ]] && kill -0 "$(cat "$LAB/vm.pid")" 2>/dev/null; }

wait_ssh() {
  for _ in $(seq 1 120); do
    if "${SSH[@]}" true 2>/dev/null; then return 0; fi
    sleep 2
  done
  echo "lab: no SSH after 4 minutes (see $LAB/serial.log)" >&2
  return 1
}

case "${1:-}" in
  create)
    mkdir -p "$LAB"
    [[ -f "$LAB/base.img" ]] || curl -fsSL -o "$LAB/base.img" "$IMAGE_URL"
    [[ -f "$LAB/disk.qcow2" ]] || qemu-img create -q -f qcow2 -b "$LAB/base.img" -F qcow2 "$LAB/disk.qcow2" 60G
    [[ -f "$LAB/id_lab" ]] || ssh-keygen -q -t ed25519 -N "" -C optum-lab -f "$LAB/id_lab"
    cat > "$LAB/user-data" <<EOF
#cloud-config
hostname: optum-lab
users:
  - name: lab
    sudo: ALL=(ALL) NOPASSWD:ALL
    shell: /bin/bash
    ssh_authorized_keys:
      - $(cat "$LAB/id_lab.pub")
ssh_pwauth: false
EOF
    cloud-localds "$LAB/seed.img" "$LAB/user-data"
    echo "lab: created in $LAB"
    ;;
  start)
    if running; then echo "lab: already running"; exit 0; fi
    sg kvm -c "qemu-system-x86_64 -enable-kvm -cpu host -smp 8 -m 16G \
      -drive file='$LAB/disk.qcow2',if=virtio -drive file='$LAB/seed.img',if=virtio,format=raw \
      -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:$PORT-:22 \
      -display none -serial file:'$LAB/serial.log' -daemonize -pidfile '$LAB/vm.pid'"
    wait_ssh && echo "lab: up (tools/lab/lab.sh ssh)"
    ;;
  provision)
    "${SSH[@]}" 'set -e
      sudo DEBIAN_FRONTEND=noninteractive apt-get update -q
      sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q linux-generic-hwe-24.04 linux-tools-generic-hwe-24.04 \
        build-essential cmake clang llvm libbpf-dev libelf-dev zlib1g-dev libssl-dev python3 python3-pip git \
        docker.io docker-compose-v2 curl nodejs
      sudo usermod -aG docker lab'
    echo "lab: rebooting into the HWE kernel"
    "${SSH[@]}" 'sudo reboot' || true
    sleep 10
    wait_ssh && "${SSH[@]}" 'echo "lab: kernel $(uname -r)"'
    ;;
  sync)
    cd "$REPO"
    # Tracked and new files, never ignored ones; submodules as their checked-out files.
    # .claude/ (local tooling, agent worktrees) never goes in.
    { git ls-files -z --cached --others --exclude-standard -- . ':!:.claude'; git submodule foreach --quiet --recursive \
        'git ls-files -z --cached | sed -z "s|^|$displaypath/|"'; } |
      tar --no-recursion --null -T - -czf - |
      "${SSH[@]}" 'mkdir -p ~/optum && tar -xzf - -C ~/optum'
    "${SSH[@]}" 'mkdir -p ~/optum/testco/keys && [ -f ~/optum/testco/keys/pseudonym.key ] ||
                 python3 -c "import secrets; print(secrets.token_hex(32))" > ~/optum/testco/keys/pseudonym.key'  # the VM'"'"'s own throwaway key
    echo "lab: synced"
    ;;
  run)
    shift
    "${SSH[@]}" "cd ~/optum && $*"
    ;;
  ssh)
    exec "${SSH[@]}"
    ;;
  stop)
    if running; then "${SSH[@]}" 'sudo poweroff' 2>/dev/null || kill "$(cat "$LAB/vm.pid")"; fi
    echo "lab: stopped"
    ;;
  *)
    sed -n '2,17p' "$0"
    exit 2
    ;;
esac
