// SPDX-License-Identifier: MIT
// Included inside NetworkControls. Native pause/snapshot ownership stays here.
void PauseReady(Dict data, const std::string& session, NativeRouteRegistry::Plan plan,
                double deadline) {
  if (disposed_ || authentication_->failed()) return;
  auto invocation = routes_.Next(plan);
  AdmitPause(data, session, std::move(plan), deadline, std::move(invocation));
}
void Fallback(const std::string& id, Done done, int operation, double original_deadline,
                    uint64_t generation) {
  auto found = paused_.find(id);
  if (found == paused_.end()) {
    done(false, "Native fallback pause is no longer available", "");
    return;
  }
  auto& pause = found->second;
  const double deadline =
      original_deadline > 0 ? std::min(original_deadline, pause.deadline) : pause.deadline;
  done = [this, deadline, reply = std::move(done)](bool ok, const std::string& error,
                                                   const std::string& json) {
    if (ok && now_() >= deadline)
      reply(false, "Native fallback exceeded its original operation deadline", "");
    else
      reply(ok, error, json);
  };
  auto invocation = routes_.Next(pause.plan);
  FallbackReady(id, std::move(invocation), std::move(done), deadline, operation, generation);
}
void FallbackReady(const std::string& id, std::optional<NativeRouteRegistry::Invocation> invocation,
                   Done done, double deadline = 0, int operation = 0, uint64_t generation = 0) {
  const auto found = paused_.find(id);
  if (found == paused_.end()) {
    done(false, "Native fallback pause is no longer available", "");
    return;
  }
  auto& pause = found->second;
  if (invocation) {
    const auto next_id = std::to_string(++route_serial_);
    auto next_pause = std::move(pause);
    GlobalRouteCallbackLeases().Revoke(callback_scope_, id);
    paused_.erase(found);
    upload_bytes_ -= next_pause.body.size();
    next_pause.body.clear();
    next_pause.replay_policy.reset();
    next_pause.replay_done = {};
    next_pause.replay_deadline = 0;
    next_pause.replay_operation = 0;
    next_pause.replay_generation = 0;
    if (har_replays_.contains(invocation->registration)) {
      paused_.emplace(next_id, std::move(next_pause));
      ReplayPaused(next_id, invocation->registration, std::move(done), deadline, operation,
                   generation);
      wake_();
      return;
    }
    if (!next_pause.public_prepared) {
      PrepareBody(next_pause.request.info, next_pause.deadline);
      next_pause.public_prepared = true;
    }
    auto event = RouteEvent(next_id, next_pause, *invocation);
    if (!event) {
      auto rejected = CefDictionaryValue::Create();
      rejected->SetString("requestId", next_pause.fetch_id);
      RejectOversizedPause(rejected, next_pause.session,
                           "Native fallback route callback could not be issued", true,
                           std::move(next_pause.har_work));
      done(false, "Native fallback route callback could not be issued", "");
      return;
    }
    paused_.emplace(next_id, std::move(next_pause));
    Publish(event);
    wake_();
    done(true, "", "{}");
    return;
  }

  auto params = pause.overrides->Copy(false);
  params->SetString("requestId", pause.fetch_id);
  FinishPause(id, "Fetch.continueRequest", params, std::move(done), deadline);
}
void FinishPause(const std::string& id, const std::string& method, Dict params, Done done,
                 double deadline = 0) {
  const auto found = paused_.find(id);
  if (found == paused_.end()) {
    done(false, "Native route is already handled or unavailable", "");
    return;
  }
  auto& pause = found->second;
  const auto fetch_id = pause.fetch_id, session = pause.session;
  auto work = pause.har_work;
  auto policy = pause.replay_policy;
  const double actual_deadline = deadline > 0 ? std::min(deadline, pause.deadline) : pause.deadline;
  GlobalRouteCallbackLeases().Revoke(callback_scope_, id);
  upload_bytes_ -= pause.body.size();
  paused_.erase(found);
  SendControl(
      session, method, params,
      [this, fetch_id, session, work, policy, actual_deadline, done = std::move(done)](
          bool ok, const std::string& error) mutable {
        policy.reset();
        if (work && ok) work->TerminalACK();
        if (work && !ok) work->Failed(error);
        if (!ok && !disposed_) {
          if (work && !session.empty() && !sessions_.contains(session))
            work->ActualChannelClosed();
          else {
            auto abort = CefDictionaryValue::Create();
            abort->SetString("requestId", fetch_id);
            abort->SetString("errorReason", "Failed");
            if (!work)
              send_(session, "Fetch.failRequest", abort, [](bool, const std::string&) {});
            else
              SendControl(
                  session, "Fetch.failRequest", abort,
                  [this, work](bool clean, const std::string& reason) {
                    if (clean)
                      work->TerminalACK();
                    else {
                      work->Failed(reason);
                      if (!disposed_) failure_("Actual HAR Fetch cleanup rejected: " + reason);
                    }
                  },
                  now_() + 1000);
          }
        }
        if (ok && now_() >= actual_deadline)
          done(false, "Native route exceeded its original operation deadline", "");
        else
          done(ok, ok ? "" : error, "{}");
        if (!disposed_ && routes_.empty() && paused_.empty())
          ConfigureAll([this](bool success, const std::string& reason, const std::string&) {
            if (!success && !disposed_)
              failure_("Could not disable exhausted native routes: " + reason);
          });
      },
      actual_deadline);
}
