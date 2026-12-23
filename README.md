# PebbleWelkeKliko
Small Afvalwijzer for Tilburg

Needs a Template sensor in Home Assistant to aggregate a series of dates:

```yaml
# Paste at the very end of configuration.yaml, against the left margin.
# The name after "template" keeps it apart from your existing "template:" block.
template kliko:
  - triggers:
      - trigger: homeassistant
        event: start
      - trigger: event
        event_type: event_template_reloaded
      - trigger: time_pattern
        minutes: 10
    actions:
      - action: calendar.get_events
        target:
          entity_id: calendar.afvalwijzer_XXXX   # <- change to your calendar
        data:
          start_date_time: "{{ today_at('00:00') }}"
          duration:
            days: 120
        response_variable: agenda
    sensor:
      - name: "Bin schedule"
        unique_id: kliko_bin_schedule
        icon: mdi:trash-can
        state: >-
          {% set events = (agenda.values() | first).events | sort(attribute='start') %}
          {{ events[0].start[:10] if events else 'none' }}
        attributes:
          place: "Tilburg"
          schedule: >-
            {% set ns = namespace(rows=[]) %}
            {% for event in (agenda.values() | first).events | sort(attribute='start') %}
              {% set ns.rows = ns.rows + [event.start[:10] ~ '=' ~ event.summary] %}
            {% endfor %}
            {{ ns.rows | join('|') }}
```
