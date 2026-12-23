#include "Calculator.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PARSE_DEPTH 32

typedef struct {
  const char *buffer;
  size_t pos;
  unsigned depth;
  int too_deep;
  char logic_log[4096];
  size_t used;
  int log_full;
} Parser;

static double parse_expression(Parser *p);

static double parse_nested(Parser *p, double (*parse)(Parser *)) {
  if (p->depth >= MAX_PARSE_DEPTH) {
    p->too_deep = 1;
    return NAN;
  }
  p->depth++;
  double value = parse(p);
  p->depth--;
  return value;
}

static void log_step(Parser *p, double left, char op, double right, double result) {
  if (p->log_full || p->too_deep)
    return;
  size_t remaining = sizeof(p->logic_log) - p->used;
  int n = snprintf(p->logic_log + p->used, remaining,
                   "<div>%g %c %g = <b>%g</b></div>", left, op, right, result);
  if (n < 0 || (size_t)n >= remaining) {
    p->logic_log[p->used] = '\0';
    p->log_full = 1;
    return;
  }
  p->used += (size_t)n;
}

static void skip_ws(Parser *p) {
  while (p->buffer[p->pos] == ' ')
    p->pos++;
}

static double parse_factor(Parser *p) {
  skip_ws(p);
  if (p->buffer[p->pos] == '-') {
    p->pos++;
    return -parse_nested(p, parse_factor);
  }
  if (p->buffer[p->pos] == '(') {
    p->pos++;
    double res = parse_nested(p, parse_expression);
    if (p->buffer[p->pos] == ')')
      p->pos++;
    return res;
  }
  char *endptr;
  double val = strtod(&p->buffer[p->pos], &endptr);
  p->pos = (size_t)(endptr - p->buffer);
  return val;
}

static double parse_exponent(Parser *p) {
  double left = parse_factor(p);
  skip_ws(p);
  if (!p->too_deep && p->buffer[p->pos] == '^') {
    p->pos++;
    double right = parse_nested(p, parse_exponent);
    double old = left;
    left = pow(old, right);

    log_step(p, old, '^', right, left);
  }
  return left;
}

static double parse_term(Parser *p) {
  double left = parse_exponent(p);
  while (!p->too_deep) {
    skip_ws(p);
    char op = p->buffer[p->pos];
    if (op == '*' || op == '/') {
      p->pos++;
      double right = parse_exponent(p);
      double old = left;
      left = (op == '*') ? left * right : left / right;

      log_step(p, old, op, right, left);
    } else
      break;
  }
  return left;
}

static double parse_expression(Parser *p) {
  double left = parse_term(p);
  while (!p->too_deep) {
    skip_ws(p);
    char op = p->buffer[p->pos];
    if (op == '+' || op == '-') {
      p->pos++;
      double right = parse_term(p);
      double old = left;
      left = (op == '+') ? left + right : left - right;

      log_step(p, old, op, right, left);
    } else
      break;
  }
  return left;
}

double evaluate(const char *expr) {
  if (!expr || !*expr)
    return 0.0;
  Parser p = {.buffer = expr};
  double result = parse_expression(&p);
  return p.too_deep ? NAN : result;
}

InfoBox fetch_calc_data(char *math_input) {
  InfoBox info = {NULL, NULL, NULL, NULL};
  if (!math_input)
    return info;

  Parser p = {.buffer = math_input};
  double result = parse_expression(&p);
  if (p.too_deep)
    return info;

  char html_output[5120];
  snprintf(html_output, sizeof(html_output),
           "<div class='calc-container' style='line-height: 1.6;'>"
           "%s"
           "<div style='margin-top: 8px; border-top: 1px solid #eee; "
           "padding-top: 8px; font-size: 1.2em;'>"
           "<b>%g</b>"
           "</div>"
           "</div>",
           p.used ? p.logic_log : "<div>Constant value</div>",
           result);

  info.title = strdup("Calculation");
  info.extract = strdup(html_output);
  info.thumbnail_url = strdup("/static/calculation.svg");
  info.url = strdup("#");

  return info;
}
