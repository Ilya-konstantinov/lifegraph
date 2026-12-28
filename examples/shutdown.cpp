// Explicit contracts for one subscription and a single possible invocation.
[[clang::annotate("lifegraph.callback:cache")]] void register_tick();
[[clang::annotate("lifegraph.stop")]] void request_stop();
[[clang::annotate("lifegraph.unsubscribe")]] void disconnect();
[[clang::annotate("lifegraph.drain")]] void await_callbacks();
[[clang::annotate("lifegraph.destroy_field:cache")]] void drop_cache();
[[clang::annotate("lifegraph.destroy")]] void finish();
[[clang::annotate("lifegraph.release")]] void free_storage();

void early_drop() {
  register_tick();
  request_stop();
  disconnect();
  drop_cache();
  await_callbacks();
  finish();
  free_storage();
}

void drained() {
  register_tick();
  request_stop();
  disconnect();
  await_callbacks();
  drop_cache();
  finish();
  free_storage();
}
