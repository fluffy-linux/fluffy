#!/usr/bin/env bash
# ci/gha-agent.sh: make a GitHub-hosted runner a Fluffy CI agent for one
# queue (AGENT_QUEUE: gha, gha-arm64 or mirror), and run its jobs until it
# has been idle: 15 minutes on gha and gha-arm64, 2 on mirror.  The -arm64
# queue is aarch64's (ubuntu-24.04-arm runners), the others x86_64's: a
# build's architecture is its runner's (swbuild's recipe checksums name
# it), so an agent refuses a queue of the other.  The scaler (the infra
# repository's terraform/scaler.tf) starts these runs.  Called by
# .github/workflows/buildkite-agent.yml, as the runner's user, which has
# passwordless sudo.
#
# The host is set up by the infra repository's provision/provision.sh (the
# host tools, ctypes.sh, ORAS, the Buildkite agent package), at
# the versions in provision/versions, for either architecture (ORAS's
# build is the machine's).  Then the pipeline's root /mnt/ci (a
# bind mount of itself, on the runner's larger /mnt disk) and the build
# directory.
#
# Environment (from the workflow):
#   BUILDKITE_AGENT_TOKEN   the cluster's agent token (an Actions secret)
#   GHCR_TOKEN              build queues: the job's GITHUB_TOKEN
#                           (packages: write), for the binary cache
#   INFRA_REF               the infra commit to provision from (default main)
#   AGENT_QUEUE             the queue to take jobs from: gha (the default)
#                           or gha-arm64; or mirror, the mirror sync's
#                           (mirror/)
#   MIRROR_APP_ID, MIRROR_APP_PRIVATE_KEY, MIRROR_APP_INSTALLATION_ID
#                           mirror only: the mirror's GitHub App (its id or
#                           client id, its private key, and its installation
#                           on the forks, looked up when empty); Actions
#                           secrets given to the mirror-agent job alone
#   GITHUB_REPOSITORY, GITHUB_SHA  (set by Actions) where the mirror's
#                           token helper and hooks come from
#
# No runner here has the world manifests' signing key: CI's sign step runs
# on a Buildkite hosted agent (ci/pipeline.py).
#
# A mirror agent runs as a user of its own, fluffy-mirror, without sudo
# (the runner's user has it, and could read any file), and takes the
# mirror queue's jobs back to back.  The App's key is root's file alone.
# Each job gets an installation token of its own from the agent's hooks
# (ci/mirror-hooks/), through the one command fluffy-mirror may run as
# root, fluffy-mirror-token (ci/mirror-token), which signs a JWT with the
# key; the token is revoked when the job ends.
set -euo pipefail

: "${BUILDKITE_AGENT_TOKEN:?the agent token of the cluster}"
INFRA_REF="${INFRA_REF:-main}"
AGENT_QUEUE="${AGENT_QUEUE:-gha}"
refuse() {
    if test -n "${!1:-}"
    then
        echo "$1 is not for $AGENT_QUEUE agents" >&2
        exit 1
    fi
}
case "$AGENT_QUEUE" in
    gha|gha-arm64)
        : "${GHCR_TOKEN:?a token that can write ghcr.io/fluffy-linux/sw}"
        refuse MIRROR_APP_PRIVATE_KEY
        ;;
    mirror)
        : "${MIRROR_APP_ID:?the id of the mirror App}"
        : "${MIRROR_APP_PRIVATE_KEY:?the private key of the mirror App}"
        : "${GITHUB_REPOSITORY:?} ${GITHUB_SHA:?}"
        refuse GHCR_TOKEN
        ;;
    *)
        echo "AGENT_QUEUE: gha, gha-arm64 or mirror, not $AGENT_QUEUE" >&2
        exit 1
        ;;
esac
case "$AGENT_QUEUE" in
    gha-arm64*) arch=aarch64 ;;
    *) arch=x86_64 ;;
esac
if test "$(uname -m)" != "$arch"
then
    echo "$AGENT_QUEUE's agents are $arch's, and this runner is $(uname -m)" >&2
    exit 1
fi

echo "--- disk"
# The runner image's preinstalled SDKs stay: removing them took 2.5
# minutes, and without that a runner still has about 65 GB free.
df -h / /mnt

echo "--- provision (infra $INFRA_REF)"
infra=/tmp/fluffy-infra
rm -rf "$infra"
git init -q "$infra"
git -C "$infra" fetch -q --depth 1 https://github.com/fluffy-linux/infra.git "$INFRA_REF"
git -C "$infra" checkout -q FETCH_HEAD
if ! sudo bash "$infra/provision/provision.sh" > /tmp/provision.log 2>&1
then
    tail -40 /tmp/provision.log
    exit 1
fi
tail -3 /tmp/provision.log

if test "$AGENT_QUEUE" = mirror
then
    # None of the build host's setup below: no KVM, no /mnt/ci, no cache
    # token.  The mirror's jobs run git against upstreams and the forks,
    # and no upstream code.
    echo "--- mirror App"
    # The App's key and ids: root's alone, in memory.
    sudo install -d -m 700 /run/fluffy-mirror
    sudo install -m 600 /dev/null /run/fluffy-mirror/app.pem
    printf '%s\n' "$MIRROR_APP_PRIVATE_KEY" | sudo tee /run/fluffy-mirror/app.pem > /dev/null
    unset MIRROR_APP_PRIVATE_KEY
    if ! sudo openssl pkey -in /run/fluffy-mirror/app.pem -noout
    then
        echo "MIRROR_APP_PRIVATE_KEY is not a private key" >&2
        exit 1
    fi
    sudo install -m 600 /dev/null /run/fluffy-mirror/app-id
    printf '%s\n' "$MIRROR_APP_ID" | sudo tee /run/fluffy-mirror/app-id > /dev/null
    if test -n "${MIRROR_APP_INSTALLATION_ID:-}"
    then
        sudo install -m 600 /dev/null /run/fluffy-mirror/installation-id
        printf '%s\n' "$MIRROR_APP_INSTALLATION_ID" | sudo tee /run/fluffy-mirror/installation-id > /dev/null
    fi

    # The token helper and the hooks, from this commit, root's.
    sudo install -d -m 755 /usr/local/libexec /etc/fluffy-mirror /etc/fluffy-mirror/hooks
    for f in mirror-token:/usr/local/libexec/fluffy-mirror-token \
        mirror-hooks/environment:/etc/fluffy-mirror/hooks/environment \
        mirror-hooks/pre-exit:/etc/fluffy-mirror/hooks/pre-exit
    do
        curl -fsSL -o /tmp/mirror-file \
            "https://raw.githubusercontent.com/$GITHUB_REPOSITORY/$GITHUB_SHA/ci/${f%%:*}"
        sudo install -o root -g root -m 755 /tmp/mirror-file "${f#*:}"
    done
    rm -f /tmp/mirror-file

    # The agent's user: no sudo but for the helper (the runner's user has
    # all of it, so a job running as that user could read the key).
    if ! id fluffy-mirror > /dev/null 2>&1
    then
        sudo useradd --system --create-home --home-dir /var/lib/fluffy-mirror \
            --shell /usr/sbin/nologin fluffy-mirror
    fi
    echo 'fluffy-mirror ALL=(root) NOPASSWD: /usr/local/libexec/fluffy-mirror-token' > /tmp/mirror-sudoers
    sudo visudo -cqf /tmp/mirror-sudoers
    sudo install -o root -g root -m 440 /tmp/mirror-sudoers /etc/sudoers.d/fluffy-mirror
    rm -f /tmp/mirror-sudoers
    # The first token, a check of the App, the key and the installation
    # before any job: refused, the run fails here.
    probe=00000000-0000-0000-0000-000000000000
    sudo -u fluffy-mirror sudo -n /usr/local/libexec/fluffy-mirror-token issue "$probe" > /dev/null
    sudo -u fluffy-mirror sudo -n /usr/local/libexec/fluffy-mirror-token revoke "$probe"

    echo "--- agent"
    # The agent's token, in a file of the agent's user (a job can read it,
    # as on the gha queue).  A clean environment, so no job inherits a
    # secret; no plugins and no hooks from the checkout, only root's.
    agent_cfg=/run/fluffy-mirror-agent.cfg
    sudo install -m 600 -o fluffy-mirror -g fluffy-mirror /dev/null "$agent_cfg"
    printf 'token="%s"\n' "$BUILDKITE_AGENT_TOKEN" | sudo tee "$agent_cfg" > /dev/null
    # Jobs back to back while the mirror queue has them (most take
    # seconds), until 2 idle minutes.  From /: the agent's user can't
    # enter the runner's directories, and hooks start where it does.
    cd /
    exec sudo -u fluffy-mirror env -i PATH=/usr/local/bin:/usr/bin:/bin \
        HOME=/var/lib/fluffy-mirror USER=fluffy-mirror LANG=C.UTF-8 \
        buildkite-agent start \
            --config "$agent_cfg" \
            --tags queue=mirror \
            --name "mirror-%hostname-%spawn" \
            --build-path /var/lib/fluffy-mirror/builds \
            --hooks-path /etc/fluffy-mirror/hooks \
            --no-plugins \
            --no-local-hooks \
            --disconnect-after-idle-timeout 120
fi

# A runner with /dev/kvm (GitHub's x86_64 Linux runners): let the agent's
# user open it, as GitHub's documentation does, for the boot and install
# tests.  Without it, they boot under QEMU's emulation (boot-test.sh).
echo "--- kvm"
if test -c /dev/kvm
then
    echo 'KERNEL=="kvm", GROUP="kvm", MODE="0666", OPTIONS+="static_node=kvm"' \
        | sudo tee /etc/udev/rules.d/99-kvm4all.rules > /dev/null
    sudo udevadm control --reload-rules
    sudo udevadm trigger --name-match=kvm
    ls -l /dev/kvm
else
    echo "no /dev/kvm"
fi

echo "--- root"
sudo mkdir -p /mnt/ci /mnt/buildkite/builds
sudo chown "$(id -u):$(id -g)" /mnt/buildkite /mnt/buildkite/builds
# A mount of its own (bootstrap.sh's FLUFFY must be one), bound on itself:
# no /etc/fstab line, the runner never rebooting.
if ! mountpoint -q /mnt/ci
then
    sudo mount --bind /mnt/ci /mnt/ci
fi
sudo install -d -m 700 /run/fluffy-ci
printf '%s' "$GHCR_TOKEN" | sudo tee /run/fluffy-ci/ghcr-token > /dev/null
sudo chmod 600 /run/fluffy-ci/ghcr-token
# Jobs back to back while the queue has them: setting a runner up takes
# about 2 minutes, and most of a world's steps take seconds.  A build agent
# waits 15 idle minutes for the next build: its root and its images
# (/mnt/ci) serve that build too, which a fresh runner would provision,
# bootstrap and fetch again (the memo of tags found serves one build: see
# ci/step).  The run ends then, or after the job it has at 195 minutes: at
# 350 (.github/workflows/buildkite-agent.yml) GitHub ends it under
# whatever step it runs, and llvm's build can take 140.  The scaler starts
# another within 10 minutes.  A job cancelled, or past its step's limit,
# has five minutes between SIGTERM and SIGKILL (the agent's own: 10 s): a
# build step keeps its compile cache in them (ci/step's cache_build).
agent_env=()
agent_flags=(--disconnect-after-idle-timeout 900 --disconnect-after-uptime 11700 --cancel-signal-timeout 300s)
# A checkout the agent's user can clean: steps run swbuild and the cache
# as root, which write the store (work/sw) in the checkout, and the agent
# (not root) cleans the checkout before each job; a job that left root's
# files there, killed or not, would fail the next job's checkout on this
# runner (Buildkite #276, #277).  So before each checkout, root's hook
# gives the checkout back to the agent's user, and lets that user into
# every directory: a CHECK killed mid-run leaves its overlay's work
# directory (swbuild's work/test-work/work), which the kernel makes mode
# 000, so that its owner alone still couldn't remove it (build 336: a
# check of build 335's, cancelled by a push, failed the next job's
# checkout on that runner, "openfdat .../work/test-work/work: permission
# denied").
sudo install -d -m 755 /etc/fluffy-ci/hooks
sudo tee /etc/fluffy-ci/hooks/pre-checkout > /dev/null << 'HOOK'
#!/usr/bin/env bash
set -euo pipefail
if test -d "$BUILDKITE_BUILD_CHECKOUT_PATH"
then
    sudo chown -R "$(id -u):$(id -g)" "$BUILDKITE_BUILD_CHECKOUT_PATH"
    sudo chmod -R u+rwX "$BUILDKITE_BUILD_CHECKOUT_PATH"
fi
HOOK
sudo chmod 755 /etc/fluffy-ci/hooks/pre-checkout
# A runner on which a step failed takes no more jobs (the user,
# 2026-12-15: "We should consider a runner poisoned on a failed step"):
# whatever a failed, cancelled or killed step left behind (root's files,
# a half-written store, a mount namespace's leftovers) can't fail the
# next job here.  After each job, root's hook asks the agent to stop
# (SIGTERM: it finishes this job, then disconnects) when the job's
# command didn't exit 0, or never ran (its checkout failed: no exit
# status); the run then ends, and the scaler starts a fresh runner for
# the work still waiting.
sudo tee /etc/fluffy-ci/hooks/pre-exit > /dev/null << 'HOOK'
#!/usr/bin/env bash
set -euo pipefail
if test "${BUILDKITE_COMMAND_EXIT_STATUS:-}" != "0"
then
    echo "--- this runner takes no more jobs: a step failed or didn't run here (exit status ${BUILDKITE_COMMAND_EXIT_STATUS:-none})"
    kill -TERM "$BUILDKITE_AGENT_PID"
fi
HOOK
sudo chmod 755 /etc/fluffy-ci/hooks/pre-exit
echo "--- agent"
# The agent's own token, in a file only this user can read (the build
# chroot can't see the host's /run).  The agent itself starts with a clean
# environment, so no job inherits a token: not BUILDKITE_AGENT_TOKEN, not
# GITHUB_TOKEN, not the Actions runtime's.
agent_cfg=/run/fluffy-ci-agent.cfg
sudo install -m 600 -o "$(id -u)" -g "$(id -g)" /dev/null "$agent_cfg"
printf 'token="%s"\n' "$BUILDKITE_AGENT_TOKEN" > "$agent_cfg"

env -i PATH="$PATH" HOME="$HOME" USER="$USER" LANG=C.UTF-8 \
    FLUFFY_CACHE_REGISTRY=ghcr.io/fluffy-linux/sw \
    FLUFFY_CACHE_TOKEN_FILE=/run/fluffy-ci/ghcr-token \
    "${agent_env[@]}" \
    buildkite-agent start \
        --config "$agent_cfg" \
        --tags "queue=$AGENT_QUEUE" \
        --name "$AGENT_QUEUE-%hostname-%spawn" \
        --build-path /mnt/buildkite/builds \
        --hooks-path /etc/fluffy-ci/hooks \
        "${agent_flags[@]}"
