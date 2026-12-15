# Dev-only: the llama-swap release binary over the Docker CLI. The binary owns the model containers through the
# mounted socket; the image itself is never built or started by the production scenario.
ARG DOCKER_CLI_IMAGE=docker:27-cli@sha256:851f91d241214e7c6db86513b270d58776379aacc5eb9c4a87e5b47115e3065c
ARG LLAMA_SWAP_VERSION=283
ARG LLAMA_SWAP_SHA256=e67806018b771a6a56fd13513442d235ffc0c50bc05e85c61f1ddb2f6298ecaa

FROM ${DOCKER_CLI_IMAGE} AS fetch
ARG LLAMA_SWAP_VERSION
ARG LLAMA_SWAP_SHA256
RUN wget -q -O /tmp/llama-swap.tar.gz \
      "https://github.com/mostlygeek/llama-swap/releases/download/v${LLAMA_SWAP_VERSION}/llama-swap_${LLAMA_SWAP_VERSION}_linux_amd64.tar.gz" \
 && echo "${LLAMA_SWAP_SHA256}  /tmp/llama-swap.tar.gz" | sha256sum -c - \
 && tar -xzf /tmp/llama-swap.tar.gz -C /tmp llama-swap

FROM ${DOCKER_CLI_IMAGE}
COPY --from=fetch /tmp/llama-swap /usr/local/bin/llama-swap
ENTRYPOINT ["/usr/local/bin/llama-swap"]
CMD ["-listen", "0.0.0.0:6973"]
