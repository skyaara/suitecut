// SPDX-License-Identifier: MIT
// What the agent's read tool gives of a page's tables and lists, against a
// real browser: a table with grouped headers, spans, fields and icons; an ARIA
// grid whose pinned columns are rows of their own; the items of a product list
// with no list markup; every row of virtual lists (fixed heights, uneven
// heights with equal rows, rows that arrive late, one that loads more at its
// end); stopping at a row and acting on it; and saying so when rows are missing.
//
// This is the case cpp.agent-reads of tests/cef, run there against the engine.
//
// usage: suitecut-native-agent_reads BROWSER OUT_DIR [cef|chromium|firefox]
// Writes OUT_DIR/results.json.
#include "suitecut/agent_driver.hpp"
#include "suitecut/simple_agent.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
using suitecut::Json;
namespace fs = std::filesystem;
namespace {
const char* const tables = R"HTML(<!doctype html><meta charset="utf-8"><title>Tables</title>
<table id="orders"><caption>Orders</caption>
<thead><tr><th rowspan="2">Order</th><th colspan="2">Amount</th><th rowspan="2">Paid</th><th rowspan="2">Status</th><th rowspan="2"></th></tr>
<tr><th>Net</th><th>Tax</th></tr></thead>
<tr><td rowspan="2">A-1</td><td>10</td><td>2</td><td><input type="checkbox" checked></td><td><select><option>Open<option selected>Sent</select></td><td><button aria-label="Delete A-1"><svg width="9" height="9"></svg></button></td></tr>
<tr><td>11</td><td>3</td><td><input type="checkbox"></td><td><input value="Held"></td><td><a href="https://example.test/a1">Open</a></td></tr>
<tr style="display:none"><td>hidden</td></tr>
<tr><td>B-2</td><td colspan="2">free</td><td><input type="password" value="hunter2"><input autocomplete="cc-number" value="4111"></td><td>Two
<div>lines</div></td><td></td></tr></table>
<table role="presentation"><tr><td>layout only</td></tr></table>
<div role="grid" aria-label="People" aria-rowcount="3" style="display:flex">
<div><div role="row" aria-rowindex="1"><span role="columnheader" aria-colindex="1">Name</span></div>
<div role="row" aria-rowindex="2"><span role="gridcell" aria-colindex="1">Ada</span></div>
<div role="row" aria-rowindex="3"><span role="gridcell" aria-colindex="1">Bo</span></div></div>
<div><div role="row" aria-rowindex="1"><span role="columnheader" aria-colindex="2">Age</span></div>
<div role="row" aria-rowindex="2"><span role="gridcell" aria-colindex="2">36</span></div>
<div role="row" aria-rowindex="3"><span role="gridcell" aria-colindex="2">41</span></div></div></div>)HTML";
const char* const products = R"HTML(<!doctype html><meta charset="utf-8"><title>Products</title>
<nav><ul><li><a href="#h">Home</a></li><li><a href="#s">Shop</a></li><li><a href="#c">Cart</a></li></ul></nav>
<main><h1>Lamps</h1><div class="grid" id="grid"></div></main>
<ol id="steps"><li>Pick</li><li>Pay</li></ol>
<script>
for (const [n,p,s] of [['Arc lamp','$40','In stock'],['Desk lamp','$25','Sold out'],['Floor lamp','$90','In stock'],['Wall lamp','$15','In stock']])
  grid.insertAdjacentHTML('beforeend',`<div class="card x${p.slice(1)}"><a href="https://example.test/${p.slice(1)}">${n}</a><p>${p}</p><p>${s}</p><button>Add</button></div>`);
</script>)HTML";
// A virtual list: MODE says how its rows are laid out and when they come.
const char* const list = R"HTML(<!doctype html><meta charset="utf-8"><title>List</title>
<h1>Invoices</h1><div id="view" role="list" aria-label="Invoices" style="height:400px;overflow:auto;position:relative"><div id="space"></div></div>
<script>
const mode=new URLSearchParams(location.hash.slice(1)).get('mode');
let total=mode==='endless'?60:mode==='uneven'?400:3000;
const tall=i=>mode==='uneven'?24+(i*37%50):36;
const starts=[0]; for(let i=0;i<4000;i++) starts.push(starts[i]+tall(i));
const label=i=>mode==='uneven'?'Row '+(i%7===0?'same':i%7===1?'same':i+1):'Invoice '+(i+1);
let busy=false,late=0;
const paint=()=>{
  space.style.height=starts[total]+'px';
  let first=0; while(starts[first+1]<view.scrollTop) first++;
  first=Math.max(0,first-2);
  for(const old of view.querySelectorAll('[role=listitem]')) old.remove();
  for(let i=first;i<total&&starts[i]<view.scrollTop+460;i++){
    const row=document.createElement('div'); row.setAttribute('role','listitem');
    row.style.cssText=`position:absolute;left:0;right:0;top:${starts[i]}px;height:${tall(i)}px`;
    row.innerHTML=`<span>${label(i)}</span><button>Open</button>`;
    row.querySelector('button').onclick=()=>{document.title='opened '+(i+1)};
    view.append(row);
  }
};
const draw=()=>{
  if(mode==='late'){clearTimeout(late);for(const old of view.querySelectorAll('[role=listitem]')) old.remove();late=setTimeout(paint,60);return;}
  paint();
  if(mode==='endless'&&!busy&&total<180&&view.scrollTop+401>=starts[total]-10){busy=true;setTimeout(()=>{total+=40;busy=false;paint();},200);}
};
if(mode==='late') total=120;
view.addEventListener('scroll',draw); paint();
</script>)HTML";
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3 || argc > 4) {
    std::cerr << "usage: suitecut-native-agent_reads BROWSER OUT_DIR [cef|chromium|firefox]\n";
    return 2;
  }
  const auto out = fs::absolute(argv[2]);
  const std::string backend = argc == 4 ? argv[3] : "cef";
  Json::array checks;
  bool all = true;
  const auto check = [&](const std::string& name, bool ok, const Json& detail = {}) {
    all = all && ok;
    Json row{{"name", name}, {"ok", ok}};
    if (!ok) {
      if (!detail.is_null()) row["detail"] = detail;
      std::cerr << "FAIL " << name << ' ' << detail.dump().substr(0, 1200) << '\n';
    }
    checks.emplace_back(std::move(row));
  };
  std::string failure;
  try {
    fs::create_directories(out);
    const auto page_at = [&](const char* name, const char* html) {
      std::ofstream(out / name) << html;
      return "file://" + (out / name).string();
    };
    suitecut::LaunchOptions options;
    options.executable = argv[1];
    options.backend = backend == "cef"        ? suitecut::BrowserBackend::cef
                      : backend == "chromium" ? suitecut::BrowserBackend::chromium
                                              : suitecut::BrowserBackend::firefox;
    auto browser = suitecut::Browser::launch(options);
    {
      suitecut::AgentDriver driver(browser);
      suitecut::SimpleAgent agent(driver);
      const auto page = browser.main_page();
      const auto open = [&](const std::string& url) {
        driver.call("navigate", Json{{"url", url}});
      };
      const auto read = [&](Json arguments) { return driver.call("read", arguments); };
      const auto refusal = [&](Json arguments) -> std::string {
        try {
          read(std::move(arguments));
        } catch (const std::exception& error) {
          return error.what();
        }
        return {};
      };
      const auto css = [](const char* selector) {
        return Json{{"kind", "css"}, {"value", selector}};
      };

      open(page_at("tables.html", tables));
      const auto both = read(Json{{"as", "table"}, {"urls", true}});
      check("the data tables are read, not the one used for layout",
            both.at("tables").as_array().size() == 2, both);
      const auto& orders = both.at("tables").at(0);
      check("grouped headers name their columns",
            orders.at("name") == Json("Orders") &&
                orders.at("columns") == Json(Json::array{"Order", "Amount / Net", "Amount / Tax",
                                                         "Paid", "Status", ""}),
            orders);
      check("spans, fields and icons are read, passwords and hidden rows are not",
            orders.at("rows") ==
                Json(Json::array{Json::array{"A-1", "10", "2", "[x]", "Sent", "Delete A-1"},
                                 Json::array{"A-1", "11", "3", "[ ]", "Held", "Open"},
                                 Json::array{"B-2", "free", "", "", "Two lines", ""}}),
            orders);
      check("a row's link comes when asked for",
            orders.at("urls") == Json(Json::array{Json{}, Json("https://example.test/a1"), Json{}}),
            orders);
      const auto& people = both.at("tables").at(1);
      check("a grid's pinned part and the rest are one row each",
            people.at("name") == Json("People") &&
                people.at("columns") == Json(Json::array{"Name", "Age"}) &&
                people.at("rows") ==
                    Json(Json::array{Json::array{"Ada", "36"}, Json::array{"Bo", "41"}}) &&
                people.at("complete") == Json(true),
            people);
      const auto some = read(Json{{"as", "table"},
                                  {"target", css("#orders a")},
                                  {"match", "held"},
                                  {"columns", Json::array{"status", "Order"}}});
      check("match and columns keep what was asked for, in the table a target is in",
            some.at("tables").as_array().size() == 1 &&
                some.at("tables").at(0).at("rows") ==
                    Json(Json::array{Json(Json::array{"Held", "A-1"})}) &&
                some.at("tables").at(0).at("rowCount") == Json(3),
            some);
      check(
          "an unknown column is refused with the names there are",
          refusal(
              Json{{"as", "table"}, {"target", css("#orders")}, {"columns", Json::array{"Total"}}})
                  .find("Amount / Net") != std::string::npos);
      check("options of rows are refused for text",
            refusal(Json{{"scroll", true}}).find("as:") != std::string::npos);
      check("text is read as before", read(Json::object{})
                                              .at("text")
                                              .as_string()
                                              .find("layout "
                                                    "only") != std::string::npos);

      open(page_at("products.html", products));
      auto items = read(Json{{"as", "list"}, {"urls", true}});
      check(
          "the main list is found without list markup",
          items.at("rows").as_array().size() == 4 &&
              items.at("rows").at(1) == Json(Json::array{"Desk lamp", "$25", "Sold out", "Add"}) &&
              items.at("urls").at(1) == Json("https://example.test/25"),
          items);
      items = read(Json{{"as", "list"}, {"target", css("#steps")}});
      check("a target chooses another list",
            items.at("rows") == Json(Json::array{Json::array{"Pick"}, Json::array{"Pay"}}), items);
      items =
          read(Json{{"as", "list"}, {"target", css("#grid .x25 button")}, {"match", "in stock"}});
      check("so does a control in one of its items", items.at("rows").as_array().size() == 3,
            items);
      check("a page with no table says what to ask for",
            refusal(Json{{"as", "table"}}).find("as:\"list\"") != std::string::npos);

      const auto lists = page_at("list.html", list);
      open(lists + "#mode=fixed");
      page.evaluate("view.scrollTop=5000");
      items = read(Json{{"as", "list"}});
      check("without scroll a virtual list says that it is not complete",
            items.at("complete") == Json(false) && items.at("rows").as_array().size() < 30, items);
      const auto started = std::chrono::steady_clock::now();
      items = read(Json{{"as", "list"}, {"scroll", true}});
      const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - started);
      const auto ordered = [&](std::size_t count) {
        if (items.at("rows").as_array().size() != count) return false;
        for (std::size_t i = 0; i < count; ++i)
          if (items.at("rows").at(i).at(0) != Json("Invoice " + std::to_string(i + 1)))
            return false;
        return true;
      };
      const auto brief = [&] {
        const auto& rows = items.at("rows").as_array();
        return Json{{"count", rows.size()},
                    {"complete", items.at("complete")},
                    {"first", rows.empty() ? Json{} : rows.front()},
                    {"last", rows.empty() ? Json{} : rows.back()}};
      };
      check("with scroll every row of 3,000 is read once and in order",
            ordered(3000) && items.at("complete") == Json(true), brief());
      check("and the list is put back where it was", page.evaluate("view.scrollTop") == Json(5000));
      std::cout << "3,000 rows in " << took.count() << " ms\n";
      items = read(Json{{"as", "list"}, {"scroll", true}, {"timeoutMs", 1000}});
      check("a read that runs out of time gives what it has and says so",
            items.at("complete") == Json(false) && items.at("rows").as_array().size() > 20,
            brief());
      items = read(Json{{"as", "list"}, {"find", "invoice 1234"}, {"scroll", true}});
      check("find stops at the row",
            items.at("found") == Json(true) &&
                items.at("rows") == Json(Json::array{Json(Json::array{"Invoice 1234", "Open"})}),
            items);
      const auto seen = agent.call("observe", Json{{"mode", "snapshot"}});
      const auto shown = page.evaluate(
          "(()=>{const r=[...view.querySelectorAll('[role=listitem]')].find(e=>e.innerText."
          "includes('1234'));const b=r.getBoundingClientRect(),v=view.getBoundingClientRect();"
          "return b.top>=v.top&&b.bottom<=v.bottom})()");
      check("and leaves it in view", shown == Json(true) && seen.at("ok") == Json(true));
      items = read(Json{{"as", "list"}, {"find", "invoice 9999"}, {"scroll", true}});
      check("a row that is not there is not found",
            items.at("found") == Json(false) && items.at("rows").as_array().empty(), items);

      open("about:blank");
      open(lists + "#mode=uneven");
      items = read(Json{{"as", "list"}, {"scroll", true}});
      check("uneven rows, some the same as their neighbour, are each read once",
            items.at("rows").as_array().size() == 400 && items.at("complete") == Json(true),
            brief());
      open("about:blank");
      open(lists + "#mode=late");
      items = read(Json{{"as", "list"}, {"scroll", true}});
      check("rows that are drawn late are waited for",
            ordered(120) && items.at("complete") == Json(true), brief());
      open("about:blank");
      open(lists + "#mode=endless");
      items = read(Json{{"as", "list"}, {"scroll", true}});
      check("a list that loads more at its end is read to its last", ordered(180), brief());
    }
    browser.close();
  } catch (const std::exception& error) {
    failure = error.what();
    all = false;
  }
  Json report{{"ok", all}, {"backend", backend}, {"checks", checks}};
  if (!failure.empty()) report["error"] = failure;
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << (all ? "PASS " : "FAIL ") << checks.size() << " agent read checks on " << backend
            << (failure.empty() ? "" : ": " + failure) << '\n';
  return all ? 0 : 1;
}
